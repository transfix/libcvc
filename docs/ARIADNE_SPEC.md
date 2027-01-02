# The Ariadne document format

This is the normative specification of an Ariadne document, a `.ari` file: what a document may
contain, and what a reader does with it. It has two halves.

- **Structure** is the JSON Schema
  [`src/cvc/ariadne/schema/ari.v1.schema.json`](../src/cvc/ariadne/schema/ari.v1.schema.json):
  which keys a document may have, and what shape each value takes.
- **Meaning** is this file: when each part is read, what it does, and what a reader reports.

[ARIADNE.md](ARIADNE.md) is the guide. It explains, shows examples and names the code; it is
informative. Where it and this file disagree, this file is right and the guide has a defect.

**Status: describes libcvc 4.0.24.** Part 1 covers the document as a whole: its text (§2), its
version gate (§3), loading (§4), starting (§5), frames (§6), programs and state paths (§7), and
every top-level block (§8). Part 2 covers what the blocks hold: the scene (§9), the widgets (§10)
and the built-ins a program calls (§11). Where libcvc does not do what this file says, §12 lists
the difference; §13 lists what is not specified yet. `ariadne_schema_test` checks that §8 has one
entry for each top-level key the schema allows, §9 one for each scene node type it has an entry
for, and §10 one for each widget type it has an entry for, and none for any other.

## Contents

1. [Conformance](#1-conformance)
2. [Document text](#2-document-text)
3. [Versions: `meta.min_libcvc`](#3-versions-metamin_libcvc)
4. [Loading](#4-loading)
5. [Starting](#5-starting)
6. [Frames](#6-frames)
7. [Programs and state paths](#7-programs-and-state-paths)
8. [Top-level blocks](#8-top-level-blocks)
9. [The scene](#9-the-scene)
10. [Widgets](#10-widgets)
11. [Built-ins](#11-built-ins)
12. [Where libcvc 4.0.24 differs](#12-where-libcvc-4024-differs)
13. [Not yet specified](#13-not-yet-specified)

## 1. Conformance

The key words MUST, MUST NOT, REQUIRED, SHALL, SHALL NOT, SHOULD, SHOULD NOT, RECOMMENDED, MAY
and OPTIONAL are to be read as described in BCP 14 ([RFC 2119], [RFC 8174]) when, and only when,
they appear in capitals.

[RFC 2119]: https://www.rfc-editor.org/rfc/rfc2119
[RFC 8174]: https://www.rfc-editor.org/rfc/rfc8174

There are two conformance classes.

- **A conforming document** is valid against the schema and keeps every rule this file gives a
  document.
- **A conforming reader** loads, starts and runs every conforming document as this file says,
  and reports what this file says to report. libcvc's loader and runtime (`cvc::ariadne`) are
  one reader; the hosts built on them (`ari`, cvcGL's `arigl`, the scripting hosts, the relay's
  server documents) are readers through them.

The schema decides which keys and value shapes are allowed. This file decides what they mean and
when they act. If this file and the schema disagree about structure, the schema is right and this
file has a defect.

Two words name what a reader does with a problem.

- **Warn:** add a diagnostic to the load's warnings (or, at run time, to the frame's warnings and
  the notification feed), and go on. A host decides how strict to be; `ari test` fails a document
  that warns, except for an optional `requires:` entry's warning (§8.3, `tests:`).
- **Refuse:** the load fails. The reader returns an error, applies nothing of the document, and,
  when it is reloading, keeps the document it was running.

## 2. Document text

### 2.1 YAML

A document is a [YAML 1.2](https://yaml.org/spec/1.2.2/) file, read by yaml-cpp.

- A document MUST be UTF-8. A reader MAY accept a byte-order mark before it.
- A file MUST hold one YAML document. A reader reads the first and SHOULD warn about any after it,
  even one that does not parse.
- Anchors and aliases MAY be used. An alias stands for a copy of its anchor's node. An alias with
  no anchor is a YAML error.
- Merge keys are not part of the format: `<<` is an ordinary key, so the schema reports it as an
  unknown key in every closed map.
- One tag is part of the format: `!clew` on a text says the text is written in clew (§2.2). A
  reader ignores any other tag, and warns about `!clew` on a map or a list.
- A map MUST NOT repeat a key. A reader SHOULD warn about a repeated key, and reads the first of
  them wherever it reads the map: by looking a key up, by going through its keys, or in the
  schema check.
- A YAML error in the document refuses the load. A YAML error in a library it imports warns and
  the import is skipped. A YAML error in a fragment it `load:`s warns and the mount is an empty
  group. A clew error (§2.2) is treated the same way in each.

### 2.2 Scalars

A scalar is text, which each key reads as it needs. Quoting changes only what YAML itself needs
quoted: `"1"` and `1` are the same value, and so are `"true"` and `true`.

- **A flag** (`$defs/flag`) is a boolean: `true`/`false`, `yes`/`no`, `on`/`off` or `y`/`n` in
  any case, or `1`/`0`.
- **A number** is a scalar that is wholly a finite number.
- **A program** (`$defs/program`) is a string holding a state_exec program, whose syntax is
  [STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md), or a bare name that a host handles (§7.5).
- **Clew** ([CLEW.md](CLEW.md)) is the program syntax's other spelling. A text tagged `!clew` is
  clew, and so are the programs of a document whose top-level `dsl:` is `clew`: `functions:`,
  `init:`, `on_tick:`, `on_key:`, `on_pointer:`, `on_signal:`, each test of `tests:`, and each
  program or predicate field (`on:`, `on_click:`, ..., `visible_when:`) of its widgets, menus,
  keys and scene nodes. `dsl:` is `sexp` (the default) or `clew`; any other value refuses the
  load. A reader
  reads each clew text as the s-expressions it reads into, in place, before the schema check
  (§4.1), so everything after reads those. Each file's own `dsl:` governs only that file.

### 2.3 The root, and the three uses of a file

The root of a file is a map, which is a document, or a sequence, which is a list of widgets and
means the same as a document holding only `root:` with that list. A reader warns about a scalar
root and loads nothing from it.

The same file shape serves three uses, and each reads a different part of it.

- **Run as the document.** Every block in §8 applies.
- **Imported as a library** (`import:`, §8). Only its `import:`, `units:` and `functions:` are
  read, and its `meta:`'s `test_only`; a reader MUST ignore its other blocks.
- **Mounted as a fragment** (`load:` or a `mounts:` entry, §4.4). Its widgets (`menubar:`,
  `menu_collapse:`, `windows:`, `overlays:`, `root:` or `children:`, `windows_menu:`, `clock:`
  and `notifications:`) and its `meta:`, `requires:`, `args:`, `import:`, `units:`,
  `functions:`, `data:`, `state:`, `init:`, `on_tick:`, `contributes:`, `shares:`, `needs:`,
  `prototypes:`, `scene:`, `scenes:` and `assets:` are read, as §8 says. Its `keys:`,
  `on_key:`, `on_pointer:` and `on_signal:` are read only when the mount holds the grant token
  for them (§11.9); otherwise a reader warns about them and ignores them. A reader warns about its
  `main_window:` (but for one that says `show: canvas`, read as what the main view shows while its
  application is in front, §8.4 `main_window:`), `front:` and `context_menu:` and ignores them. A
  `mounts:` entry's `relay:` is joined and a `load:` fragment's warns and is ignored (§8.6); a
  `mounts:` entry's `saved:` keys are kept in its application's record and a `load:` fragment's
  `saved:` warns and is ignored (§8.3, `saved:`); a `mounts:` entry's `tests:` are kept for
  `ari test --mounted` (§8.3); and a host that reads `world:` reads a fragment's for its scene
  (§8.6). A sandboxed fragment's `python:` refuses the mount (§8.6). Its other blocks are ignored.

### 2.4 Extension keys

A key that starts with `x-` is an extension key. It MAY appear in the document map and in every
widget map. A reader MUST ignore it. Tools MAY use extension keys for their own data.

## 3. Versions: `meta.min_libcvc`

`meta.min_libcvc` is the oldest libcvc the document needs. A document SHOULD declare it, and the
schema requires it whenever `meta:` is present. A reader warns when a document declares none.

A version is compared as up to three numeric components, `major.minor.patch`.

- Text from the first `-` or `+` on is ignored, so `4.1.0-rc1` and `4.1.0+abc` are `4.1.0`.
- A `v` or `V` and spaces are skipped. Any other character ends the version.
- A missing or empty component is 0, so `4` is `4.0.0` and `latest` is `0.0.0`.

A reader MUST refuse a document whose `min_libcvc` is newer than the reader, before it checks or
reads anything else in it. A document too new for the reader may use keys the reader's schema
does not know, so it is refused, not checked. Each fragment carries its own `meta:` and is gated
the same way when it is mounted, on its own: a `load:` fragment too new for the reader warns and
is an empty group, and a `mounts:` entry is refused when it opens. Libraries are not gated.

In this version of the format `min_libcvc` selects no behaviour. It is only the gate: no key
means something different because of it.

`meta.schema` is the version of the `.ari` schema the document is written to: 1, this file's,
when none is written. A reader MUST refuse a document written to a version it does not have, at
the same point as the `min_libcvc` gate and with the same consequences for a fragment, since it
cannot check it. This version of the format has only version 1; a later version may give keys a
new meaning, and the document says which it means by `meta.schema`.

## 4. Loading

### 4.1 The order of loading

A reader loads a document in these steps. A refused step ends the load.

1. **Read and parse** the file (§2.1). A YAML error refuses.
2. **The version gate** (§3). A document too new, or written to a schema version the reader
   does not have, refuses.
3. **The clew texts** (§2.2) are read as s-expressions, then **the schema check** of the
   document (§4.2). A clew error refuses, at its line and column in the file.
4. **`customs:`.** A required custom type or block the reader lacks refuses; an optional one warns.
5. **`channels:`, `lint:` and `args:`.** A malformed `args:` refuses.
6. **Composition** (§4.4): the document's imports, recursively, then its own `units:` and
   `functions:`.
7. **The widget tree** (§8, UI): `menubar:`, then `windows:`, then `overlays:`, then `root:` (or
   `children:`), then the widgets the settings make (`windows_menu:`, `clock:`,
   `notifications:`). Each `include:` and `load:` expands where it stands. Then the document's
   `context_menu:`.
8. **The widget nesting check** (§4.5). Past the limit refuses.
9. **The scene:** `prototypes:`, `scene:`, `data:`, `assets:`, `scenes:`. Then the scene nesting
   check (§4.5). Past the limit refuses.
10. **The programs** are taken: `init:`, `state:`, `on_tick:`, `on_key:`, `on_pointer:`,
    `on_signal:`, `keys:`, `tests:`. None runs yet.
11. **The channel lint** (§8, `channels:`). A violation under `strict` refuses.
12. **Host blocks** (§4.6): each registered block's parser runs on its value.

The order the top-level keys are written in does not matter, with three exceptions:

- registered host blocks are handed to their parsers in the order they are written;
- the order of a widget list is the order of its widgets, and of the mount ids their `load:`s
  get (§4.4);
- where two definitions clash and the later one wins (imports, functions), "later" is document
  order.

### 4.2 The schema check

A reader that has a JSON Schema validator checks the document against the schema right after the
version gate. It also checks each library when it imports it, each fragment when it mounts it
(after the mount's `args:` are substituted), and each `include:` expansion, as a widget, after
its args are substituted and its slots filled. A reader without a validator checks nothing, and
says so when asked to validate.

- Each problem warns, with the file, line and column it is at, the context (`include <unit>`
  for an expansion) and the JSON pointer of the value. A schema problem never refuses a load.
- The check goes at most 128 levels of YAML deep (`kMaxSchemaDepth`), counting the document, or
  the `include:` expansion, as level 1. A file deeper than that is not checked; instead it gets
  one problem at its first value past the limit.
- The allowed top-level keys are the schema's, plus each block a host has registered (§4.6) and
  each block the document declares in `customs:`.

### 4.3 What refuses, and what only warns

A load is refused for:

- a YAML error in the document (§2.1);
- a `min_libcvc` newer than the reader, or a `meta.schema` version it does not have (§3);
- a required `customs:` widget type or block the reader lacks (a node type: §9.6);
- a malformed `args:`;
- a widget tree or scene past the nesting limit (§4.5);
- a channel violation under `lint: {channels: strict}`;
- at start, a required `requires:` entry the host lacks (§5.1), or bad arguments when the host
  validates them.

Everything else this file calls a problem warns: schema problems, unknown widget keys, an
unknown unit, an import or fragment that cannot be read, a cycle, a limit on imports or mounts.

### 4.4 Composition

`include:`, `import:`, `load:`, `functions:` and `mounts:` are the five ways a document uses other
text. The guide's §6 explains each with examples.

**`include:`** instantiates a unit (a widget template, from `units:`) where it stands.

- The unit is copied, and each `{name}` token in its values is replaced by the site's arg or else
  the unit's declared default. Tokens are replaced in values only, never in keys, in one pass;
  args are scalars; a token no arg names stays as written.
- Slots are filled after args are substituted.
- The expansion shares the scope it stands in: its binds resolve as the site's do.
- A unit that includes itself, directly or not, warns and is not expanded again. An unknown unit
  warns and is an empty group.

**`import:`** merges libraries' `units:` and `functions:` into the document.

- A library's URI resolves against the importing file's directory. A library's own imports are
  merged before its units.
- When two libraries define the same name, the later one wins and the reader warns. The
  document's own unit wins over every library's, without a warning, unless it is marked
  `fallback:` (a flag): then it is used only where no library defines its name.
- A library imported twice, or in a cycle, is read once; the repeat is skipped without a warning.
- Imports nest at most 32 deep, and at most 4096 libraries are read. Past either warns.

**`load:`** mounts a fragment (§2.3): an isolated module.

- The fragment is parsed on its own: its own units, its own base directory, nothing imported by
  the document.
- Its mount id is its `as:`, or else its URI's file name, with every character outside
  `[A-Za-z0-9_]` replaced. A second mount with the same id at the same level gets `_2`, a third
  `_3`, and the reader warns. The mount's scope is `includes.<id>`, under the scope it stands in
  (§7.2).
- `{i}` and `{key}` in `as:` are kept as written, for a repeated mount's instances to fill in
  (§7.2). `{key}` without `repeat: {children: ...}`, or `{i}` without any `repeat:`, warns and is
  taken literally, as `_key_` or `_i_`.
- A fragment that mounts itself, directly or not, warns and is an empty group. Mounts nest at
  most 32 deep, and a document mounts at most 256 fragments. Past either warns, and the mount is
  an empty group.
- The mount's own keys (`as`, `name`, `args`, `functions`, `link`, `channels`) are evaluated in
  the scope it stands in. Its `args:` are substituted into the fragment before it is parsed, as an
  `include:`'s are.
- `name:`, a state key or a read-lane expression worked out each frame, names the module as an
  application (the guide's §5.25) when it gives text that is not empty. Otherwise the fragment's
  `meta.name` names it, or else its mount id.
- `argv:` is the module's command line, which the fragment's own `args:` block parses (§8.1,
  `args:`).
- `repeat:` mounts the fragment once per instance, each in a scope of its own (§7.2, and §10.2's
  `repeat:`).
- `grants:` and `deny:` say what the module is granted (*Grants*, below).
- `view:` says where the module's scene (§9) is drawn: `window`, its own scene window (the
  default), or `main`, the main view. With `main`, the first frame the module is drawn makes it
  the document's front application (§8.4, `front:`). That needs the document's `front:` key, and a
  scene of the module's that this host draws; without either, the reader warns and the scene stays
  in its window. A `load:` under `repeat:`, or inside another mount, is never put in the main
  view. Any other value warns and means `window`.
- `in_background:` says whether the module's world keeps stepping while its scene is drawn
  nowhere: `run` (the default) or `hold`. Held, the module's scene clock (§9.10), and with it its
  world, holds while no view drew its scene in the last frame (its scene window closed or
  collapsed, and the module not in the main view), and runs again once a view draws it. Its
  programs run either way. Any other value warns and means `run`.

**Grants.** A `load:` site's `grants:` and `deny:` say what its module may reach beyond its scope,
of what the module's `requires:` asks for (§11.9). A `mounts:` slot's are the most any of its
entries may get (below).

- Without `grants:`, the defaults are granted: `extend.tray` and `extend.settings`. `grants: []`,
  or `grants:` with no value, grants nothing. Otherwise `grants:` is a list of grant tokens. An
  item `{delegate.signals: [...]}`, `{net.origin: [...]}`, `{proc.run: [...]}`,
  `{access.settings: [...]}` or `{access.settings.read: [...]}` grants that token for only the
  signals, origins, programs or shared settings it lists, unless the list also holds the token
  bare.
- `deny:`, a token or a list of them, takes those tokens away from what `grants:` grants, or from
  the defaults.
- An item that is not a grant token, a list on any other token, an origin that cannot be read, or
  a `deny:` entry that is not a grant token warns and is ignored. A `grants:` that is neither a
  list nor a map warns, and the defaults are granted.
- What a document grants is bounded by what it holds itself: a module grants its own mounts only
  the tokens it holds, only the signals it takes and only the origins it holds by `net.origin`, so
  a grant never widens down the tree; `proc.run` passes on only the host's lines it may run,
  a program narrowed to those lines of it. The outermost document is not bounded. It grants `access.*`
  and `request.*` tokens though it holds none of them itself, since it is the one that answers
  them.
- A mount holds a granted token only when its `requires:` asks for it, except the defaults, which
  it holds whenever they are granted. `access.settings` grants `access.settings.read` too. A
  `net.origin` entry that lists origins holds those of them that the grant covers. A `proc.run`
  entry that lists `programs:` holds those the grant covers: the same line, or one line of a
  program the grant names bare; a program it names bare, against a grant that lists only some
  of that program's lines, holds those lines. A bare `proc.run` ask holds what the grant covers.
- A required grant token, or a required origin, that is not granted refuses as a missing required
  entry does (§5.1): a `load:` module's refuses the document, and a `mounts:` entry's refuses that
  entry. An optional one warns.

**`functions:`** are `(defun …)` forms every program of the document can call. Imported
functions come first, then the document's own. A document's own function replaces an imported
one of the same name, without a warning unless the one it replaces was granted to it by a mount,
which warns. A form that is not a `defun` warns and is skipped.

**`mounts:`** are slots a document opens at run time. The loader reads only the slot; each entry
is loaded when it opens, as a `load:` fragment is, with its own version gate (§3) and
`requires:` check (§5.1). An entry that is refused is not mounted; the document goes on. A
document has at most 256 mounts open, nested at most 32 deep.

Each child of the slot's state key is an entry, which the document's programs write: its `uri`, the
document to open, and leaves such as its `args`, `argv` (§8.1, `args:`), `grants`, `catalog`,
`background`, `view` and `limits` (§7.5) (the guide's §6.8 lists them all). A key that a slot's
field names with `bind:` is resolved in the slot's scope.

- **`allow:`** is the URI prefixes that may be mounted: one, a list, or `{ bind: <key> }`, the
  key's children's values, or else its own value, read each time an entry opens. Absent or empty,
  any URI may be mounted. Otherwise an entry whose URI starts with none of them is refused before
  any of its document is read. A local path, the entry's and each prefix's, is compared made
  absolute against the directory of the slot's document and canonical, and a prefix that ends in
  `/` matches only under that directory. Any other URI is compared as written.
- **`catalog:`**, in the same three forms, lists the local files that are the document's
  catalog, which run as `local` (*Principals*, below).
- **`grants:`** and **`deny:`** are the most any entry is granted, as a `load:`'s are what its
  module is granted (*Grants*, above). An entry's own `grants` (a child per token, or one value
  split at spaces and commas) picks from them: of the tokens it names, only those the slot grants
  are granted, and only those the slot asks for are asked. An entry whose `grants` change is closed
  and opened again with them, its state kept and its `init:` not run again.
- **`grants: { grant: [...], ask: [...] }`** grants its `grant:` list (the defaults when it is
  absent) and puts the tokens in `ask:` to the user when an entry's `requires:` asks for them. A
  reader asks the user and keeps the answers for the run, with the mount's. An entry that requires
  an asked token is held, its `status` `asking`, before any of its programs runs, until the user
  answers: allowed, it opens holding the token; denied, it is refused, naming it. An entry that
  asks for one as optional opens without it, and is opened again holding it, its state kept, if
  the user allows it later. A token both granted and asked is granted. Any key but `grant` and
  `ask` warns. A slot with `opening:` asks on its sheet instead, for the entries it opens (below).
  A `load:` site asks no one: there `ask:` warns, and its tokens are not granted.
- **`in_background:`** says for each entry what a `load:`'s `in_background:` says for its module,
  unless the entry's own `background` is `run` or `hold`: `run` (the default), `hold`, or
  `{ bind: <key> }`, read each frame, where a key holding `hold`, `1` or `true` means `hold` and
  anything else `run`. Any other value warns and means `run`.
- **`processes:`** says whether an entry runs with an operating-system process of its own. `own:`
  is a flag or `confined`, the default: on where the reader's platform confines the processes it
  starts, off elsewhere. `refuse_unconfined:`, a flag, off by default, refuses an entry that would
  run not isolated (below). `max:`, 0 to 127 (16 by default), is the most such processes at once.
  With `bind:`, each is read from that key's leaf of the same name each time an entry opens, and
  the written field is only the default for a leaf that holds no such value. It applies to an
  entry that runs sandboxed in a slot whose own document runs as `local`: what a sandboxed document
  mounts runs where that document does.
  - With `own` on, such an entry is held, its `status` `starting`, until its process has started
    and answered. Nothing of its document runs before then, its `init:` included. Past `max`, the
    entry is refused, naming the limit.
  - An entry that opens after one asked for later opens its windows behind that one's, without
    the focus, so the order they stack in does not depend on which process answered first. A
    modal window, and one raised by `tree.<id>.raise`, still comes to the front.
  - A process that fails to start, or stops, stops the entry: its `status` is `stopped` and its
    `error` the reason. An open entry's programs, windows and menus go, as at Quit, and its state
    stays. The entry is never opened in the reader's own process instead. Nothing restarts it;
    opening it again starts another process.
  - Its programs run in its process: its `init:`, its `on_tick:`, every handler and what they
    spawn. They reach files, the network and the rest of the reader only through host verbs,
    which the reader runs for them, checked against the entry's sandbox and its grants as they
    are at the call. Its writes reach the reader's state only under the entry's own subtree, never
    a key the reader keeps there (`tree.*`, `ariadne.*`, `args`, `argv`, and a running world's
    keys), and only within its memory cap. Three kinds of those keys take a value from it, as they
    take one from a document in the reader's process: the `open` of one of its document's own
    windows and the `tab` of one of its own tab sets (`tree.<id>.open`, `tree.<id>.tab`); the
    budget it asks for its own actions (`ariadne.limits.<cap>`, §7.5, which its outer document
    holds to a most); and, while its world runs, the world's inputs, the keys the world reads and
    does not write (a vehicle's spawn request, say).
  - The files its scene names are parsed in its process: a `geometry` node's `source: {file}` and
    each asset's; the `source: {file}` of a `volume`, `volren`, `volslice` or `volume_slice` node;
    an `sdf:`'s `mesh` (§9.3); a `material: {texture}`; the model a clip track poses (§9.10); a
    `dem` heightfield's `file:`; a `mesh_lab`'s, `fe_lab`'s or `contour_lab`'s source file, one a
    program writes later included, a `contour_lab`'s with the files its format reads beside it (a
    Reconstruct series' section files) and with its `read` params; and a `generated_world`'s
    `terrain_file` and `building_library`. So is the mesh that a `mesh` or `sdf` data generator's
    params name, for a request the entry makes. A molecule file named as a mesh (`.pdb`, `.ent`,
    `.pdb1`, `.cif`, `.mmcif`, `.pqr` or `.xyzr`) has its surface made there, and only the mesh
    comes back.
  - The reader resolves and fetches each file as it would to read it, sends the process its bytes,
    and checks what comes back before it uses it: a mesh of at most 16 Mi vertices and 32 Mi
    triangles, contours of at most 16 Mi vertices, a volume of at most 1024³ voxels, a picture of
    at most 8192 pixels a side and 40 million pixels, each index in range and each vertex finite,
    within what is left of the entry's memory cap. What it keeps counts toward that cap. It builds
    from what came back in its own process: it fits and places a mesh, makes an SDF, a
    heightfield's ground or a world, simplifies a generator's mesh, and tiles contours. A built-in
    mesh (a bare path that ends in `.bunny`) has no file, and the reader makes it.
  - None of these files is parsed in the reader's process instead. One that cannot be
    parsed in the entry's process, or whose result the reader refuses, is not used, and the
    reader says why, naming the node (`its sandbox process is not running` while there is none).
    The node is not built; but a texture's node is drawn without the texture, a clip track does
    not pose its node, a `generated_world` makes its first world from the default terrain and city
    (its `world.status` saying why), a `building_library` is looked for where it is when none is
    named, a `contour_lab` is built with no contours (a later load keeps the ones it has), its
    `status` saying why, and a data generator's request fails. A heightfield's or a
    `generated_world`'s file for a terrain generator other than `dem` is refused, not read.
  - Its scene's procedural nodes have caps on their parameters, as the table says. A node with a
    parameter past its cap as the document wrote it is not built, nor are its children, and the
    reader warns, naming the node, the parameter and the cap. So is each node with a `body:` past
    the first 1024 of one scene. A parameter written as anything but a number is not checked
    here. A key a program writes later is read at its cap: `forest_trees`' `forest.count`,
    `forest.levels` and `forest.branches`; `nav_swarm`'s `swarm.agents`, which a `private` belief
    also holds to 16 Mi cells; and `generated_world`'s `world.trees`, `world.rocks`,
    `world.buildings` and `world.tree_gen` (each under the node's `keys:` when it has one, §9.6).
    An entry opened in the reader's own process has none of these caps, and its files are parsed
    there.

    | Node type | Parameter | Cap |
    |---|---|---|
    | `forest_trees` | `count` | 500 |
    | `forest_trees` | `levels` | 5 |
    | `forest_trees` | `branches` | 4 |
    | `cloud_sky` | `variants` | 8 |
    | `cloud_sky` | `layers` | 32 |
    | `nav_swarm` | `agents`, or without it the number of its `vehicles:` | 5000 |
    | `nav_swarm` | `grid` | 256 |
    | `nav_swarm` | with `belief: private`, agents × grid × grid | 16,777,216 cells |
    | `generated_world` | `trees`, after its `preset` | 5000 |
    | `generated_world` | `rocks`, after its `preset` | 2000 |
    | `generated_world` | `buildings`, after its `preset` | 1000 |
    | `generated_world` | `tree_gen`, after its `preset` | 7 |
    | `entity_layer` | `promote` | 256 |
    | `entity_layer` | `threshold` | 256 |
    | `ribbon` | `capacity` | 1,000,000 points |
    | `ribbon` | `source: {depth}` | 64 |
    | any node with `source: {sdf}` | its `dim` | 256 a side |
    | a scene (`scene:`, or a `scenes:` entry) | nodes with a `body:` | 1024 |

  - The reader confines the process where the platform lets it, so that it opens no file, no
    connection and no process of its own. An entry whose process is not so confined shows *not
    isolated* on its badge.
  - A reader that cannot start such processes opens the entry in its own process, sandboxed as
    any `file:` or `remote:` entry is, and adds *not isolated* to its badge.
  - With `refuse_unconfined` on, an entry that would be badged *not isolated* is refused instead,
    its `error` saying why: before its process starts where the reader starts none or its platform
    confines none, and when its process answers where that process is not confined. Nothing of
    its document runs. An entry with `own` off is not badged, so not refused.
  - A malformed `processes:` warns. One that is not a map runs every entry in the reader's own
    process; a field that cannot be read keeps its default.

**Principals.** Each entry runs as a principal, from where its document came. It runs as `local`
when its URI is a `cvc://` or `state://` one, or a local file that the slot's `catalog:` lists (a
listed path that ends in `/` lists every file under it) or that the entry's own `catalog` marks;
but in a slot whose document is itself sandboxed, such an entry runs as that document's principal.
A link (`http://`, `https://`) always runs as `remote:`, and any other local file as `file:`. A
`file:` or `remote:` entry runs sandboxed (§11.1). In a slot whose document is sandboxed, an entry
whose URI that document may not read itself is refused before any of its document is read. An
entry whose `catalog` changes while it is open is opened again, its state kept, when that changes
its principal.

A slot's `opening:` decides how an entry opens whose document runs sandboxed, as a `file:` or
`remote:` principal. It does nothing for an entry that runs as `local`, and a slot without it opens
every entry as above.

- **Its settings** are `open:`, `any` (the default) or `catalog`, and the flags `ask:` and
  `refuse_unsigned:`, off by default. With `bind:`, a state key resolved in the slot's scope, each
  is read from that key's leaf of the same name each time an entry opens, and the written field is
  only the default for a leaf that holds no such value. The key's `trusted.<i>` rows
  (`publisher`, `key` and `asks`, numbered from 0 up to the first row with neither a publisher nor
  a key) are the publishers the user trusts. A malformed `opening:` warns; the slot still has one,
  and each field that cannot be read keeps its default.
- **`open: catalog`** refuses the entry before any of its document is read. Otherwise, answers
  kept at the entry's mount id for a different URI are dropped.
- **`refuse_unsigned:`** refuses the entry, once its document is read and before any of its
  programs runs, unless its signature is verified, retired or unbound: valid, and by a key its
  publisher lists, lists as retired, or does not list. An unsigned document is refused, and so is
  one whose signature this host cannot check. (A signature that is not valid refuses the document
  whether or not `refuse_unsigned:` is on.)
- **The sheet.** The entry is held, its `status` `asking`, before any of its programs runs, its
  `init:` included, when its document asks for more than the sandbox gives: a token the slot puts
  to the user (`grants: {ask: [...]}`), or a host verb its `requires:` lists that the host has,
  that is not sandbox-safe (§11.7) and that the entry's `verbs:` does not grant, which the user
  has not yet answered. It is held too when `ask:` is on and the user has not yet let this URI open
  at this mount id. A reader then shows a sheet: the document's name and description, where it
  comes from, its signature, who asked to open it, each thing it asks for (the origins of a
  `net.origin` with it) and its size. Its answers are *Allow*; *Cancel*; *Open without them*, only
  when nothing it asks for is required; and *Always trust this publisher*, only when the document
  is signed and the slot has `bind:`. *Cancel* removes the entry, and nothing of it has run. The
  other answers are kept with the mount's answers and the entry opens with them: *Allow* grants
  what it asks for, *Open without them* none of it, and *Always trust this publisher* grants it
  and adds a `trusted.<i>` row holding what was allowed. An entry that asks for nothing more, and
  needs no consent, opens at once.
- **A trusted publisher.** A document whose verified publisher is a row's `publisher`, or whose
  signing key is a row's `key` (unless its publisher lists that key as retired), opens without
  the sheet when what it asks for is all in that row's `asks`.
- **The badge.** An entry opened by `opening:` carries a badge: where its document comes from (a
  link's host, or a file's directory), its signature, and who asked to open it (the entry's
  `requested_by`). A reader shows it after the title of each of the entry's windows and, as an
  item that runs nothing, among the commands at the end of its application menu, and writes it to
  the entry's `badge`.

**URIs.** A reference with `://` names its scheme; anything else is a file path. A relative path
resolves against the referring file's directory (or, for a document read from a string, the
working directory). `file` reads regular files only, up to 16 MiB. `cvc://` searches
`CVC_ARIADNE_PATH`, then the host's extra directories, the install's, the compiled-in data
directory, then the working directory. `cvcpkg://ORG/NAME[@VERSION]/PATH` names the file at PATH
in a cvcpkg data package; a scene node's files may name one (§9.3). A scheme no handler serves is
an error for that reference: the import, mount or picture it names is skipped with a warning.

### 4.5 How deep a document nests

A widget tree MUST NOT nest deeper than 256 levels (`kMaxNesting`). Each widget is a level, and so
is each `include:` and each `load:` on the way to it. A scene MUST NOT nest deeper than 256
levels either, where each node and each `use:` of a prototype is a level. A reader refuses a
document past either limit, and the error names the file, line and column of the first widget or
node past it and the `include:`s, `load:`s or `use:`s on the way. The guide's §6.7 gives the
stack each level costs.

### 4.6 Host blocks

A host MAY register a parser for a top-level key the loader does not read itself
(`register_ari_block`). A registered parser runs at the end of the document's load, on the
block's value, and may add data and warnings to the load. Registering one of the loader's own
blocks does nothing. A registered parser runs on the document's block only, never on a library's
or a fragment's. The loader itself carries a fragment's `relay:` and `world:` to the host, and
refuses a sandboxed fragment that has `python:` (§8.6).

A top-level key that is neither the loader's nor registered is ignored. The schema check warns
about it, unless the document declares it in `customs:` as a block. A reader SHOULD also warn
about a script or network block (`python:`, `wasm:`, `server:`, `relay:`) that no host in the
process handles, since the document then runs without its code.

## 5. Starting

### 5.1 The order of starting

When a host runs a loaded document, it does these steps in order.

1. **`requires:`** (§8). A required entry the host lacks refuses, naming every missing entry, so
   nothing of the new document is applied. An optional entry it lacks warns. A required entry of
   a `load:` fragment refuses the whole document; a required entry of a `mounts:` entry refuses
   only that entry.
2. **`args:`** are parsed from the host's command line and published read-only: the list at
   `argv`, and each argument at `args.<name>`. A host that validates arguments refuses bad ones.
3. **`data:`** entries are linked at `<prefix>.data.<name>`.
4. **`keys:`**: each binding's keys are written at `keys.<id>`. A new document overwrites them; a
   reload of the same document writes only the ones that are unset, so the user's rebindings
   survive it.
5. **`state:`** seeds are written (§8).
6. **`init:`** runs, after the document's `functions:`, as one program (§7.5). If it fails, the
   reader warns and the document goes on.
7. The resident handlers (`on_tick:`, `on_key:`, `on_pointer:`, `on_signal:`) are started, and
   the channel policy (`channels:`) is installed.
8. The scene is realized, on a host that draws scenes (§9). A host that does not draws nothing of
   it but MAY run its physics world on the scene clock (§9.11); it warns that the scene is ignored
   when it runs neither, unless the document's `requires:` lists `gl.scene` as optional, whose
   warning in step 1 says so already.
9. The widget tree is handed to the next frame.

Every step after the first sees the document's `args:`, so a seed, a data entry or `init:` may use
them.

### 5.2 Reload

A host MAY reload a document when its files change. A reload runs §4 and §5 again. If the new
load is refused, the host keeps running the old document. On a reload:

- `state:` is written and `init:` runs again;
- the top-level resident handlers are stopped and started again;
- the state tree is not cleared, so values the old document wrote stay unless the new one writes
  them;
- a `mounts:` entry whose files changed is reloaded on its own, without reloading the document.

A `load:` module's `state:` and `init:` run once per mount, the first time the mount is drawn
(§6), and again only after a Restart.

### 5.3 Restart

Restart applies to an application, a document mounted as one (the guide's §5.25). It:

1. stops the application's resident handlers and its running actions;
2. removes its state subtree and clears its notifications.

The next frame then plants its holes again, publishes its command line (`argv`, `args.<name>`) and
its `keys:` defaults, links its `data:` at `data.<name>`, writes its `state:`, runs its `init:`
and starts its `on_tick:`, as at its first mount.

## 6. Frames

A reader runs a document in frames. Each frame has two parts: the drain, where programs run, and
the walk, where the widget tree is drawn.

**The deferred-intent rule.** Drawing a widget never runs a handler. When a widget fires (a click,
an edit, a key binding), its handler is queued, and it runs in the next drain, before the next
walk. A program therefore never runs in the middle of drawing, and the walk sees the state the
drain left. There are three exceptions, all writes the walk makes itself:

- a widget's committed edit writes its `bind:`;
- a widget's `def:` seeds its `bind:` when the key is unset;
- when a `load:` module is first drawn (§5.2), its holes are planted, its command line published
  (`args:`), its datasets linked (`data:`), its `state:` written and its `init:` run.

**In the drain:**

- queued handlers are submitted, in the order they were queued;
- `on_tick:` is posted one tick, unless one is already waiting, so ticks never pile up;
- key and pointer events are delivered to `on_key:` and `on_pointer:` in the order they happened,
  none merged or dropped;
- the scheduler then runs every program, under the frame's budget (§7.5).

**In the walk:** a pending new tree (from a reload) replaces the old one first, and the old one's
holes are torn down. Then `mounts:` are reconciled with their slots, and the tree is drawn.
Read-lane expressions (§7.5) are evaluated as their widgets are drawn.

### 6.1 The focus

A running document has one keyboard focus. It is on one of the document's windows or on the main
view, never on both; while an application with no window open holds it (rule 1), it is on no
window. The *focused application* is the mounted application (§4.4) whose window has the focus,
the application that holds it on no window (rule 1), or, while the main view has it, the *front
application* (`front:`, §8.4). It is the document itself for the document's own windows, for the
reader's own prompts, and for the main view with nothing in front. The main view may also have the
focus with no application: after `(app-focus "")` (§11.7), and when rule 2 or 4 leaves the focus
there while the front application waits for attention. A mounted document receives key-downs
(`keys:`, `on_key:`) and interrupts (`on_signal:`) only while its application is the focused one
(§8.3); a key-up goes where its key-down went. The document's own `on_key:` sees every key.

**The stack**, from the bottom:

- the main view;
- windows, in the backend's order;
- the reader's sheet and its question about an asked token (§4.4) or about an application's
  request to change what the main window shows. They stay above every window and take the focus as
  they open, but block nothing: a click elsewhere moves the focus, and the reader keeps them above
  the window that takes it;
- the *modal prompts*: a modal window (`modal:`, §10.3), a `message_box:` or `file_dialog:`
  (§10.3) or the verbs that open one (§11.7), and the reader's file picker;
- menus, notices and the host's own panels, which never take the focus.

The focus moves as in a click-to-focus window manager:

1. **The user's act gives the focus.** An application the user puts in front takes the focus on
   the main view, and no window keeps it. These acts count: the application menu's *Show in the
   main view*; *Allow* on the notice that asks; and the document's own choices, which are the
   user's because the document is the window manager: `(app-view AS "main")`, a value its
   programs write to `front:`, a `load:`'s `view: main` and a `mounts:` entry's `view`. An
   application the user raises takes the focus in its windows, which come forward, the last one
   raised holding it. These acts count: *Bring to front*, a window picked in the Windows menu,
   *Show in a window*, `(app-view AS "window")`, an entry's `view: window`, and `(app-focus AS)`.
   An application in front with no window open takes the focus on the main view instead; one
   neither in front nor with a window open takes it on no window. The Windows menu's *Main view*
   gives the main view the focus.
2. **An application's own request does not take the focus.** A `(app-request-view "main")`
   granted without the user (the `override` is `always`, or the user allowed an earlier request in
   the run) puts the application in front. It takes the focus as well only if it has the focus
   already, the user's own input to it came within the last second, the user has given no input
   (a key, a press or a gamepad's button) to anything since it opened, or the main view had the
   focus with nothing in front. Otherwise
   the focus stays where it was, and the application asks for attention: the reader writes
   `ariadne.apps.<key>.attention` as `1` (`<key>` is the application's key in the reader's
   application mirror, guide §5.25) and marks its menu, until it gets the focus, leaves the front
   or quits. The same holds for a mounted application's own windows. While it has no focus and
   none of these holds, a window of its own that is raised (`tree.<id>.raise`, whoever writes it,
   or a maximize) comes forward without the focus, a window it opens opens without it, and a modal
   window it opens is held, neither drawn nor blocking, until it gets the focus; each asks for
   attention. An application that such a request displaces from the main view keeps the focus, if
   it had it, in its windows (rule 4).
3. **A click focuses what it lands on.** A press on a window focuses and raises that window. A
   press on the main view, with any button, over no window, that the host's UI did not take, puts
   the focus on the main view, whatever window held it: the front application gets it, or the
   document with nothing in front. The main view is not raised; windows stay over it. Of a press
   on the main view and a press on a window, the later one wins. The press is still input: it
   reaches the front application's `on_pointer:` and main canvas, and the document's
   `on_pointer:`. A press the host's UI took (a menu, the menu bar, a notification, a panel of the
   host's) moves no focus, and a key it took reaches an application only while one of that
   application's windows has the focus.
4. **What goes passes the focus on.** The reader orders the windows, the main view and each
   application that held the focus on no window (rule 1) by when they last had the focus, a window
   that never had it after those that did. When the focused window closes or stops being drawn,
   the first in that order that is still there gets the focus: a window still drawn, of an
   application still running; an application still running, again on no window; or the main view,
   as by a press (rule 3) but for no application while the front application waits for attention.
   When the application that has the focus on the main view leaves the front, by Escape held,
   *Show in a window*, `(app-request-view "window")`, an `override` set to `never`, a withdrawn
   grant or another application put in front by a request, its windows come forward with the
   focus, its scene's window as it comes back, as a window leaving full screen keeps the focus;
   with none, it passes the focus on as a closed window does. An application that quits, closes,
   stops or is unmounted passes the focus on in the same way, itself and the applications in it
   left out, the main view they held included. `ariadne.focus` never names an application that is
   not running. A frame that shows a picture or a video full screen instead of the windows
   (`fullscreen:`, §10.3) moves no focus.
5. **A modal prompt holds the focus.** A modal prompt takes the focus as it opens. While one
   shows, no application receives a key or an interrupt, except the application whose own modal
   window is the top prompt, which is the focused application then; the user raising that
   application (rule 1) focuses its modal window. A raise brings a window forward behind the
   prompt, without the focus. The user's other acts of rule 1 are kept, and so is an
   application's own raise that rule 2 lets take the focus, the last one winning. When the last
   modal prompt closes, the act kept takes effect; with none, the focus goes back to what had it
   before the prompt opened, moved by rule 4 if its application left the front meanwhile, or
   passes on by rule 4 if that has gone. Escape held still sends the front application back while
   a prompt shows. `app-open` naming an application already open is its requester's request: it
   is raised behind a sheet, a question or a modal prompt without the focus, and is not kept for
   later (§11.7).
6. **The host's window.** When the host's own window loses the system's focus, or a browser page
   is hidden, no focus moves inside the document. Every held key is let go: the document's
   `on_key:` and the application that received each key's press receive its release, and a hold
   of Escape ends.

**What the reader writes.** In the document's scope, `ariadne.focus` holds the focused
application's scope relative to the document (`includes.<as>`), or `""` for the document, and
`ariadne.focus_on` is `main`, `window` or `none` (rule 1's application with no window open). In
every document's own scope, the outermost document's and each running mounted document's,
`ariadne.focused` is `1` while that document is the focused application and `0` otherwise; in the
outermost document's scope, `1` means that no application has the focus. While one of the
reader's prompts has the focus, `ariadne.focus` is `""`; while a modal window has it, the
window's document is focused. Each leaf is written when it changes.

**Order.** A change of focus that a verb makes takes effect before the next drain routes keys
(§6); one that a menu item makes takes effect by the end of the frame after the click, once that
frame's drain has routed the keys posted before it. A press on the main view moves the focus
before the keys posted after it are routed; a press on a window moves it by the end of that frame.

## 7. Programs and state paths

### 7.1 The bind rule

Every state path a document writes outside a program (a `bind:`, a `state:` key, a `data:` name, a
hole's target) resolves against the scope it is written in:

- a path with a leading `/` is from the application's root, with the `/` removed;
- otherwise it is `<scope>.<path>`, or the path as written when the scope is empty;
- an empty path stays empty.

### 7.2 Scopes

- **The document's scope** is a prefix the host chooses. Hosts that run several documents use
  `ui.docs.<id>`; a document that drives a scene uses the scene's prefix. A document MUST NOT
  depend on the prefix's value.
- **A mount's scope** is its `includes.<id>` resolved against the scope the mount stands in
  (§4.4). The mount's own keys are evaluated in the outer scope; everything in the fragment, in
  the mount's.
- **A repeated mount** (`repeat:`, §10.2) gets its instance's key after its scope, so each
  instance has its own: `.<i>` under a count, and `.<name>`, the child's name, under
  `repeat: {children: KEY}`. A character of the name other than a letter, a digit, `_` or `-` is
  `_` there, so a name is always one segment. An `as:` holding `{i}` or `{key}` gives the scope
  with them filled in instead: `as: "{key}"` mounts each child at `includes.<name>`.
- **A mount repeated over a key's children** is its child, not a place. A child added or taken out
  leaves the other instances' scopes, and so their state, `init:` and residents, as they were. A
  child taken out has its resident stopped and its instance freed; its state stays under its
  scope. If the child comes back, the instance is made again over that state, and its `init:` is
  not run again.

### 7.3 Confinement and holes

A program is confined to its scope. Its `state-*` paths are relative to the scope, and it has no
way to name anything outside it: no leading `/`, no `..`.

A mounted module sees nothing of its parent's state unless the mount grants it a hole with
`link:`.

- `name: target` grants `name`, inside the module's scope, as a read-write view of `target`,
  which resolves in the scope the mount stands in.
- `name: {to: target, mode: ro|rw}` grants it read-only unless the mode is `rw`. A missing mode
  is read-only. Any mode but `ro` or `rw` warns and is read-only. Modes compare without
  regard to case.
- A hole name with a leading `/` would escape the module's scope: it warns and is skipped.
- A read through a hole reads the target; a write through a read-write hole writes the target,
  and a write through a read-only hole stays inside the module.
- Holes are planted when the mount is first drawn and torn down when its tree is replaced.

A mount's `channels:` does for message channels what `link:` does for state: it names the
channels outside its own that the module may use. Its modes are `link:`'s: `name: target` lets
the module send and receive on `target`; `name: {to: target, mode: ro|rw}` lets it only receive
unless the mode is `rw`, and a missing mode is `ro`. A `msg-send` on a receive-only grant fails
with a `PermissionError` and sends nothing. A mount's `functions:` names the document's functions
the module may call.

### 7.4 Isolation

A host MAY run each document in its own scheduler group, with its own budget, so that one busy
document does not starve another (the guide's §2.5). A document stays in the shared group when it
has no prefix, uses sign-in (`oidc`), or has a read-write hole whose target lies outside its
prefix.

### 7.5 The two lanes

Programs run in one of two lanes.

**The read lane** evaluates the expressions a widget reads as it is drawn: `bind:` expressions,
`visible_when:`, `enabled_when:`, `disabled_when:`, `tooltip:` when it starts with `(`,
`options:`, `repeat:` and `color:`.

- A read-lane expression MUST NOT write state, send a message, or wait. Only the read-lane
  built-ins (and `has?`) are available, and only these special forms: `if`, `begin`, `and`,
  `or`, `let`, `while`, `for`, `lambda`, `defun`, `set`, `return`, `quote`, `yield`, `break`,
  `<-` and `ref`. `<-` of a state place or an element calls `state-put`, `set-nth` or
  `set-attr`, which the read lane does not have, so there it assigns a name only (§11.2).
- Each expression runs under a budget: by default 100,000 steps and 5 ms, and all of a frame's
  together 30 ms.
- An expression that fails makes its widget fail safe, and the reader warns once per expression:
  a failed `visible_when:` hides, a failed `enabled_when:` disables, a failed text or `options:`
  is empty, a failed `color:` is the default colour, and a failed `repeat:` count keeps the last
  count it gave (0 before any). A `tooltip:`, a `badge:`, an action menu item's label, a tray
  icon's badge or a heatmap's tooltip that fails shows as written, without a warning: such text is
  more likely meant literally than a broken expression. An expression skipped because the frame's
  budget ran out keeps its last good value without a warning.

**The action lane** runs everything else: widget handlers (`on:`, `on_click:` and the other
`on_*` keys), key bindings, `init:`, the resident handlers and `tests:`.

- An action has the full environment (§11), but for `init:`, which runs before the runtime starts
  and so lacks the runtime's own verbs (§11.1). Its writes are confined to its scope (§7.3), and a
  pointer handler gets an `event` dict.
- Each action runs under a budget: by default 5,000 steps, 0.1 s and 4 MiB; 0 lifts a cap.
  `init:` gets 10,000,000 steps and 5 s.
- The outermost document's budget is the application's settings `ariadne.limits.action_max_steps`,
  `ariadne.limits.action_max_time` (seconds) and `ariadne.limits.action_max_memory` (bytes), at its
  root. A host sets them, and so may that document's `state:` (§8.3). Each is read as an action
  starts, and one that is not a number that size keeps its default.
- A mounted document's budget is its outer document's: that of the document whose `mounts:` slot
  opened it. The outer document gives it others with the entry's leaves `limits.action_max_steps`,
  `limits.action_max_time` and `limits.action_max_memory`. With the leaf `limits.own_max.<cap>` it
  lets the mounted document set that cap itself: the mounted document's own `ariadne.limits.<cap>`,
  in its scope, is then its cap, held to the leaf's value. The entry's leaves are in the outer
  document's scope, which a sandboxed document cannot write (§4.4). Whatever they say, no cap is
  more than the outer document's, so no document gives a mount of its own more than it has.
- A `load:` fragment's actions run under its document's budget.
- A process an action starts has the action's budget as its own (§11.6, *Processes*).
- An action MAY wait (on a message, a timer, a network reply); it then resumes in a later drain.
- An action that is a bare name, not a program, is handed to the host's handler of that name. A
  name the host does not handle does nothing.
- An action that fails, or runs out of budget, ends; the reader warns once.

**Resident handlers** are the document's `on_tick:`, `on_key:`, `on_pointer:` and `on_signal:`.
Each is one long-lived program that waits for an event, binds it to `event`, runs its body, and
waits again.

- `on_tick:` gets the string `"tick"` once per frame.
- `on_key:` and `on_pointer:` get a dict with `kind`, `key`, `mods`, `repeat`, `x`, `y`, `dx`,
  `dy`, `button` and `clicks`.
- `on_signal:` gets `{kind: "signal", signal, source}`. A document with `on_signal:` handles the
  signal: the host does not apply its default (quitting, for Ctrl-C).
- Each step of a resident runs under a step budget (by default 0.05 s; 1 s in the browser), with
  no total cap.
- A resident that fails or is killed warns and is started again: at once, then after 1, 2, 4 …
  up to 64 frames. One that stops 8 times within 100 frames of starting is given up, with a
  warning. One that cannot start at all is given up at once.

## 8. Top-level blocks

Each top-level key the schema allows has an entry here. **Schema** names its structural half;
**When** says in which step (§4.1, §5.1, §6) it acts; **Guide** points at the explanation.

### 8.1 The document

#### `meta:`

**Schema:** `$defs/document/properties/meta`. **When:** load step 2.

Provenance and the version gate. `name` names the document: as an application (the guide's
§5.25) and in process views, and the host writes it to `ariadne.name`. `author`, `description`
and `version` are provenance only; a reader MUST NOT change behaviour by them. `min_libcvc` is
the gate, and `schema` the schema version the document is written to (§3). A fragment's `meta:`
gates the fragment. `test_only`, a flag, marks a library only a test run imports (`import:`).
**Guide:** §5.2, §13.

#### `dsl:`

**Schema:** `$defs/document/properties/dsl`. **When:** load step 3, before the schema check.

How the file's programs are written: `sexp` (the default) or `clew` ([CLEW.md](CLEW.md)). With
`clew`, the texts of `functions:`, `init:`, `on_tick:`, `on_key:`, `on_pointer:`, `on_signal:`
and each test of `tests:` are clew, and so is the code inside a test: the `run:` of a test written
as a map, and in a scripted test each `run:` step's program and each `wait:` step's expression
(`wait: EXPR` and `until:`), while a step's keys, typed text, targets and numbers are read as
written (`tests:`, *Scripted input*). So is each `$defs/program` or `$defs/predicate` field of
the widgets, menu items, key bindings and scene nodes under the blocks that hold them (`on:`,
`on_activate:`, `on_add:`, `on_change:`, `on_click:`, `on_drag:`, `on_drag_end:`,
`on_drag_start:`, `on_expand:`, `on_hover:`, `on_hover_end:`, `on_link:`, `on_pick:`,
`on_remove:`, `on_select:`, `visible_when:`, `enabled_when:`, `disabled_when:`); a data block
such as `state:` is read as written. A text tagged `!clew` is clew in any file. A
reader reads each clew text as the s-expressions it reads into, in place (§2.2), so the schema
check and everything after read those. Any other value refuses the load. Each file's own `dsl:`
governs only that file: a library it imports and a fragment it mounts say their own.
**Guide:** §5.1.

#### `customs:`

**Schema:** `$defs/document/properties/customs`. **When:** load step 4.

The custom types and blocks the document uses: each entry names one `widget:`, `node:` or
`block:`, with `required:`. A required widget or block the reader lacks refuses the load; an
optional one warns. A declared block is allowed by the schema check (§4.2). A node type is checked
by the host that draws scenes. A custom widget type the reader cannot draw is drawn as a
placeholder. The schema checks the own keys of the custom types libcvc bundles and of those the
host registered a schema for (guide §14.5), and leaves any other custom type's open.
**Guide:** §5.1, §5.4.

#### `requires:`

**Schema:** `$defs/document/properties/requires`. **When:** start step 1.

What the document needs from its host: capability tokens, functions and widget types, each
required or optional. See §5.1 for what a missing entry does. A program asks the same questions
at run time with `(has? …)`. **Guide:** §5.7.

#### `args:`

**Schema:** `$defs/document/properties/args`. **When:** parsed in load step 5, published in start
step 2.

The document's command line: `name: type`, or `{type, default, help, required, positional}`. The
arguments are read-only state: the list at `argv`, each at `args.<name>`. A malformed block
refuses the load.

A fragment's `args:` is its own command line, which its mount passes: a `load:` site's `argv:`,
or a `mounts:` entry's `argv`. It is parsed as the document's is, and published in the mount's
scope, at `argv` and `args.<name>`, before the fragment's `init:` runs; with no `argv` passed,
each argument takes its default. A malformed block, an `argv` it does not accept (one missing a
required argument included) or `--help` refuses the mount, with the fragment's usage: a `load:`
warns and is an empty group, and a `mounts:` entry is refused. A fragment with no `args:` block
that is passed an `argv` gets it at `argv`, unchecked. A fragment that has an `args:` block, or is
passed an `argv`, gets no `link:` hole at `args` or `argv` or under either: such a hole warns and
is skipped. None of this is the mount's own `args:` key, whose values are substituted into the
fragment's text before it is parsed (§4.4). **Guide:** §5.6.

A script that `cvc exec` runs has no document, so no `args:` block: it gets its words at `argv`,
and declares the same command line with `parse-args` (§11.8).

#### `lint:`

**Schema:** `$defs/document/properties/lint`. **When:** load step 5, applied in step 11.

How strictly the document's channel use is checked: `channels: strict` (the default), `warn` or
`off`, and `quiet`. Any other value warns and means `strict`. It applies only when the document
has `channels:`. **Guide:** §8.

#### `channels:`

**Schema:** `$defs/document/properties/channels`. **When:** load steps 5 and 11; start step 7.

The message channels the document's programs use: each a name, or `{channel, shared, global,
capacity, full, tee}`.

- At load, every program of the document (`init:`, the residents, `tests:`, `functions:`, key
  bindings and widget handlers) is checked for a channel it does not declare. Under `strict` a
  use refuses the load; under `warn` it warns; under `off` it warns unless `quiet`.
- At run time, a program's `msg-send`, `msg-recv`, `msg-pending`, `msg-close` and `msg-stats` on
  an undeclared channel fail. Channels starting with `#` (the runtime's own), declared globals and
  channels a mount grants are always allowed.
- `capacity:` is how much the channel holds: a whole number of messages (`256`, at most
  1,048,576), or of payload bytes with a unit, `B`, `KiB`, `MiB` or `GiB` (`64KiB`, at most
  1 GiB). A string or bytes payload counts its length; any other value its CBOR's, which is what
  `msg-send` puts on the state bus for it. `full:` is what a program's send finds when the channel
  is full: `drop` (the message is dropped and counted), `refuse` (the send gives
  `{status "error" path reason "full"}`) or `wait` (the sender waits for room). Either one gives
  the channel a policy, whose other half is the
  undeclared rule's: 1024 messages, `drop`. A bad value of either warns, and the entry's whole
  policy is left out, the good half too: the channel is declared with none. A `global:` entry's
  policy is the application-root channel's. A document that uses `capacity:` or `full:` sets
  `meta.min_libcvc` to 4.0.24, the first release that has them, or later: an older reader
  doesn't know them, and its sends would never refuse or wait. §11.6 says what a send, a receive
  and a close do with a policy.
- `tee:` is a list of at most 8 channels, each of which gets a copy of every message the channel
  takes (§11.6). It gives the channel a policy as `capacity:` does. Each is checked at load as a
  program's channel is, and again when the document starts, whatever `lint.channels` says: one
  that is not a declared channel, or `/x` a declared global, is left out with a warning, and so
  is a sandboxed document's `/x`. The check is the declaring document's: a program that sends on
  the channel, a sandboxed module through a grant included, gets the copies, and its send is never
  refused for one. A `tee:` that is not a list, names more than 8, a `#` channel, the
  channel itself, or an empty name warns and is ignored whole; a name given twice is kept once.
  A document loaded with `load:` or mounted doesn't read its `channels:`, `tee:` included.
  A document that uses `tee:` sets `meta.min_libcvc` to a release that has it (one after 4.0.24):
  an older reader doesn't know it, and makes no copies.

A document with no `channels:` is not checked. **Guide:** §8.

### 8.2 Composition

#### `import:`

**Schema:** `$defs/document/properties/import`. **When:** load step 6.

Libraries whose `units:` and `functions:` the document uses: each a URI, or a map with `uri:` and
`optional:`, a flag. A library that cannot be found warns, unless it is optional; one that does
not parse warns either way. A library whose `meta:` says `test_only: true` is imported only when
the host runs the document's tests (`ari test`, `arigl test`) or by a library that is test-only
too; elsewhere a reader MUST skip it, with a warning, so its functions never replace a host's
verbs in a running document.
**Guide:** §6.2, §13.

#### `units:`

**Schema:** `$defs/document/properties/units`. **When:** load step 6; expanded in step 7.

Widget templates, by name, that `include:` instantiates (§4.4). A unit may declare `args:` with
defaults, and `fallback:`, a flag, to yield to a library's unit of the same name (§4.4). A unit
is checked as a widget when it is included, after its args are substituted. Units have no effect
until included. **Guide:** §6.1, §6.2.

#### `functions:`

**Schema:** `$defs/program`. **When:** load step 6; run as the prelude of every program.

`(defun name (params) body…)` forms that every program of the document can call (§4.4). A mount
MAY grant its functions to the module it mounts; grants carry down through nested mounts.
**Guide:** §6.6.

### 8.3 State and programs

#### `data:`

**Schema:** `$defs/document/properties/data`. **When:** load step 9; linked in start step 3.

Datasets in the state tree: `name: URI`, or `{uri | generate, path, as, params, load}`. Each is
linked at `<prefix>.data.<name>` from a store the host shares between documents. A `uri:` MAY be
`{arg: <name>}`, taken from the document's arguments. A lazy entry loads when it is first asked
for.

A fragment's `data:` is its own. Its URIs resolve against the fragment's directory, and each entry
is linked at `data.<name>` in its mount's scope, from the same shared store, before the fragment's
`state:` and `init:`: a `load:` module's when its mount is first drawn (§5.2), and again after a
reload of the document; a `mounts:` entry's as it opens, and again when the entry is reloaded. An
entry whose `uri:` is `{arg: <name>}` takes that argument of the fragment's own command line
(§8.1, `args:`). A relative value resolves where it was written: one the `argv` passes against the
directory of the document that passes it, an `args:` default against the fragment's. An argument
the fragment's `args:` does not declare, or one not given with no default, warns and the entry is
not loaded. A sandboxed fragment's entry is checked as any URI its `data:` names. **Guide:**
§5.17.

#### `keys:`

**Schema:** `$defs/document/properties/keys`. **When:** load step 10; seeded in start step 4.

Rebindable key actions: `id: {label, key, on}`. The keys bound to each action are state, at
`keys.<id>`, so the user may rebind them; the host adds a Controls window for that. A key-down
that matches queues the action's `on:` for the next drain (§6).

A fragment's `keys:` are read only when its mount holds `delegate.keys` (§11.9). They are then its
own: its bindings' keys are at `keys.<id>` in its mount's scope, written there only where unset,
and a key-down that matches queues the action's `on:` in that scope. A key-down reaches a
fragment only while its application has the focus (§6.1), no modal prompt but its own shows, no
text field outside it has the keyboard, and no binding of the document, or of a mount around it,
has the key. A key the host's UI took reaches it only while one of its own windows has the focus.
Without the token they warn and are ignored. **Guide:** §5.3, §6.3.

#### `state:`

**Schema:** `$defs/state_tree`. **When:** load step 10; written in start step 5, and for a
fragment when its mount is first drawn.

Starting values for state keys: a map of paths to literal values, written under the document's
scope (§7.1) just before `init:` runs, on every load and reload.

- A map's keys are path segments joined by dots. A key MAY hold dots itself. A top-level key
  starting with `/` is from the application's root; no other key may start with `/`. A fragment's
  or a mounted document's `/ariadne.limits.action_max_steps`, `/ariadne.limits.action_max_time` and
  `/ariadne.limits.action_max_memory` are written in its own scope instead, where they ask for its
  own budget (§7.5).
- A scalar is written as written (§2.2): `paused: 0` writes `0`, `ready: true` writes `true`.
- A list of scalars is written as its items joined by commas.
- A key with no value writes `""`.
- A key that is not a path (an empty segment, `..`, a leading or trailing dot) warns and is
  left out. A list holding a map warns and is left out. A key given twice warns, and the later
  value is used.

Since `init:` runs after it, `init:` reads the seeds and may override them, and a seed wins over
a widget's `def:`, which seeds only an unset key. A fragment's `state:` is written at its mount's
scope, once per mount (§5.2). **Guide:** §5.3.

#### `saved:`

**Schema:** `$defs/document/properties/saved`. **When:** load step 7; written back in start step
5, after `state:` and before `init:`, by a host that keeps settings.

The state keys, relative to the document's scope, whose leaves a host keeps across runs: a key or
a list of keys, each a path of segments of letters, digits, `_` and `-`. A host that keeps settings
(AppRuntime::set_settings_store) writes the kept leaves under those keys back over the `state:`
seeds, except a key the host set before the load, and keeps what changes; it also keeps, for each
application the document's `mounts:` open, that application's remembered answers, budget,
settings pages' values and the leaves under its own `saved:` keys, and writes them back as it
opens. A key that is not such a path warns and is left out; a reader MUST NOT write back a kept
leaf outside the keys.

The outermost document's `saved:` says what its own file keeps; with no `saved:` block, nothing is
kept, its applications' records included. A `mounts:` entry's `saved:` is its application's: its
leaves are kept in the application's record in the outermost document's file, found again by the
application's principal and its document's absolute URI (never by its id, so another document
opened under the same id gets none of them), keyed relative to the application's scope. They are
written back the first time it opens in a run, after its `state:` seeds and before its `init:`,
over the seeds, and only under the keys its `saved:` names as it opens, whatever the record says;
the outermost document's own leaves never hold them. A host may cap what it keeps of one
application's `saved:` leaves, keeping what it kept last past the cap. It then warns once, naming
the application's document, and again only if they pass the cap again after fitting under it
(libcvc: 256 KiB of keys and values, the keys relative to the application's scope, said in the
notification feed). A `load:` fragment's `saved:` warns and is ignored: its keys are its
document's to keep. The capability `saved.mounted` (§11.9) holds while a host keeps them.
**Guide:** §5.31.

#### `init:`

**Schema:** `$defs/program`. **When:** start step 6, and for a fragment when its mount is first
drawn.

A program that runs once per start, after `state:`, with the document's `functions:` before it.
It runs in the action lane with `init:`'s budget (§7.5). If it fails, the reader warns and the
document goes on. A fragment's `init:` runs in its mount's scope, once per mount and again after a
Restart (§5.2, §5.3). **Guide:** §5.3.

#### `on_tick:`

**Schema:** `$defs/program`. **When:** started in start step 7; one tick each frame (§6).

The tick resident (§7.5). A fragment's `on_tick:` runs in its mount's scope, while the mount is
drawn; it keeps running across a reload when its scope and program are unchanged.

- Before each frame's tick the reader writes, in the scope of each document or mount that ticks,
  `ariadne.frame.index` (the frames that ticked, from 1), `ariadne.frame.time` (seconds since the
  first) and `ariadne.frame.dt` (seconds since the last; 0 on the first). The tick's message is
  still `"tick"`.

**Guide:** §2.3.

#### `on_key:`

**Schema:** `$defs/program`. **When:** started in start step 7; each key event (§6).

The key resident (§7.5). A fragment's is read only when its mount holds `delegate.keys`. It then
runs in its mount's scope, as an action rather than a resident, once for each key event its
application gets (`keys:` says which key-downs; a key-up goes where its key-down went). Without
the token it warns and is ignored.

- `ariadne.input.keys` holds the keys held now, by the names `on_key:` gets, in the order they
  went down, as a JSON list (`["Left","Space"]`, `[]` for none) that `(json-parse ...)` reads. It
  is written when it changes, whether or not there is an `on_key:`. The document's scope always
  has it. A ticking mount's scope has it only while its application has the focus (§6.1), holds
  `delegate.keys`, no modal prompt but its own shows and no text field outside it has the keyboard
  (`keys:` above, without its bindings' check): it is written the keys held as that starts, and
  `[]` once as it stops. A key the host's UI took is not held, and a repeat is not a second key.
  When the host says its window lost the focus, every key is let go (§6.1, rule 6).
- `ariadne.input.pads.<slot>` holds what the gamepad the host has in that slot (0 to 3) reads now:
  a JSON object of its inputs that are not zero, to a thousandth (`{"A":1,"LeftX":-0.5}`, `{}` for
  none). A button is 1: `A`, `B`, `X` and `Y` (by position, as an Xbox controller has them), `LB`,
  `RB`, `Back`, `Start`, `Guide`, `LeftStick`, `RightStick`, `DPadUp`, `DPadDown`, `DPadLeft`,
  `DPadRight`. A trigger is 0 to 1: `LT`, `RT`. A stick's axis is -1 to 1, left and up below zero:
  `LeftX`, `LeftY`, `RightX`, `RightY`. They are as the gamepad reports them: no dead zone is
  applied, so a stick at rest may read a few hundredths. `ariadne.input.pad` is slot 0's. Each is
  written when it changes, whether or not there is an `on_key:`, only in the one scope that has the
  focus (§6.1): the document's while no application has it and no application's modal prompt shows,
  or a ticking mount's while it gets `ariadne.input.keys`. It is written `{}` once as that stops,
  as it is when the host says its window lost the focus. A scope no gamepad was held in has
  neither leaf. arigl reads the first gamepad plugged in, as slot 0; a terminal has none.

**Guide:** §2.3, §6.3.

#### `on_pointer:`

**Schema:** `$defs/program`. **When:** started in start step 7; each pointer event (§6).

The pointer resident (§7.5). A fragment's is read only when its mount holds `delegate.pointer`. It
then runs in its mount's scope, as an action rather than a resident, once for each pointer event
over one of its application's windows, or over the main view while its application is in front
there; a button's moves and its release go to the application it went down over. Without the
token it warns and is ignored. **Guide:** §2.3, §6.3.

#### `on_signal:`

**Schema:** `$defs/program`. **When:** started in start step 7; each signal the host receives.

The signal resident (§7.5). Its presence means the document handles signals itself. A fragment's
is read only when its mount holds `delegate.signals`, which `{delegate.signals: [...]}` limits
to the signals it lists. It then runs in its mount's scope, as an action rather than a resident,
for each such signal passed on to it. A document with no `on_signal:` of its own passes on each
signal the host receives: an interrupt (`SIGINT`, `SIGQUIT`) to the application that has the
focus (§6.1), and to none while a modal prompt that is not its own shows; any other signal to every
application. A document with one passes signals on itself, with
`app-signal` (§11.7). Without the token it warns and is ignored. **Guide:** §2.3, §6.3.

#### `tests:`

**Schema:** `$defs/document/properties/tests`. **When:** load step 10; run only by `ari test` and
`arigl test`.

A map of test name to test. A test is a program; or a map of `run:`, its program, and
`max_steps:`, a whole number, the step cap it runs under in place of the run's (§7.5; 0 for no
cap); or a list of input steps (*Scripted input*, below). Each program is written as the
document's are (`dsl:`): clew under `dsl: clew`. A `tests:` that is not a map, and an
entry that is none of these, warns and is ignored. In the map form, a key other than `run:` and
`max_steps:` warns and is ignored, and a `max_steps:` that is not a whole number warns, and the
test runs under the run's cap.

A reader that is not testing ignores them, apart from checking them for the channels they use. A
test run also checks the functions they call (§11.9), so a test that calls one the host lacks
fails the run with that load warning. In a test run, after the first frame, each test runs as an
action, in document order, each once the one before has ended. `(quit [code])` ends the run with
a code from 0 to 255, and the first code stands; `(assert …)` fails the test. A document fails
its test run on a load warning or error, on any warning in a frame, on a failed test, on a
non-zero quit or a quit before every test has ended, or on a timeout (30 s unless the host says
otherwise). The warning an optional `requires:` entry the host lacks gets (§5.1) does not fail
it: the run reports it as a note. A `mounts:` entry's `tests:` are kept, and
`ari test --mounted` runs the document as the one entry of a shell made for the run, its tests
in its mount's scope; a `load:` fragment's are ignored.

**Scripted input.** A test written as a list of steps is input, played as the host plays what its
user types and clicks, a step a frame, from the frame after the test starts. Each step is a map
of one key:

| Step | What it does |
|---|---|
| `key: NAME`, `key: [NAME, …]` | presses each key, one a frame |
| `type: TEXT` | types the text in one frame, a character an event; a newline is Return and a tab Tab |
| `click: TARGET`, `click: {TARGET, button: B}` | presses and releases button B there: `left` (the default), `middle` or `right` |
| `hover: TARGET` | moves the pointer there, with no button held |
| `wheel: {at: TARGET, up: N}`, `wheel: {at: TARGET, down: N}` | turns the wheel N notches there, N from 1; one notch down when it gives neither |
| `wait: N`, `wait: {frames: N}` | lets N frames be drawn, N from 0 |
| `wait: (EXPR)`, `wait: @PATH`, `wait: {until: EXPR}` | until a read-lane expression (§7.5) is truthy |
| `wait: {text: TEXT}`, `wait: {gone: TEXT}`, `wait: {id: ID}` | until the screen shows TEXT, no longer shows it, or draws the widget whose `id:` is ID |
| `run: PROGRAM` | runs the program as a test is run, and waits until it ends |

- A key's name is `Tab`, `Return` (or `Enter`), `Escape` (or `Esc`), `Backspace`, `Delete`,
  `Insert`, `Left`, `Right`, `Up`, `Down`, `Home`, `End`, `PageUp`, `PageDown`, `Menu`, `F1` to
  `F12`, `Space` or one character, after any of `Shift+`, `Ctrl+` (or `Control+`) and `Alt+` (or
  `Meta+`), in any case. A character alone is typed as text, in its own case. `Ctrl+` takes a
  letter, and `Alt+` a printable ASCII character.
- A target is a widget's `id:` (the value alone, or `{id: ID}`); `{text: TEXT}`, the first place
  the screen shows TEXT, row by row from the top; or a cell, `[COLUMN, ROW]` or
  `{cell: [COLUMN, ROW]}`, counted from 0 at the top left. A map has exactly one of the three. A
  click on text longer than one byte lands on its second cell.
- A step with a target waits until the target is drawn. That wait, and a wait other than a frame
  count, gives up after the step's `timeout:` (seconds, above 0, in its map), 10 by default. The
  run's timeout still bounds the whole document.
- Each event goes where the host's own input goes: to the widgets first, then what they do not
  use to the document's `on_key:` and `on_pointer:`. A step sees the frame drawn last, and what it
  did shows in the next one. A wait that holds, and a `run:` that has ended, let the next step go
  in the same frame.
- Under `ari test --mounted`, waits read the mount's scope and `run:` runs in it. A script has no
  `max_steps:`: its `run:` steps run under the run's cap.
- A step's code is written as the document's programs are: under `dsl: clew`, a `run:` step's
  program and a `wait:` step's expression are clew (`- run: assert {@ui.n == 2} "two"`,
  `- wait: '@ui.n == 2'`, `- wait: {until: '@ui.n == 2'}`), and a `!clew` tag makes one of them
  clew in any document. A `wait:` that is a whole number is a frame count in either. Written as
  s-expressions, a `wait:` expression is in parentheses or is a state path (`'@ui.done'`, which
  `(ref "ui.done")` prints as).
- A step that does not happen fails its test: a target or a wait still not met at its timeout, a
  `run:` that raises or is killed, or a step that sends input on a host that takes none
  (`arigl test`: `this host takes no scripted input`). The report names the step, by its number
  from 1 and as written (a `run:` step as `run`, a clew `wait:` in clew), gives why
  (`not on the screen after 10 s`, `still on the screen after …`, `still false after …`,
  `no widget with that id on the screen after …`, or the program's exception), and shows the
  screen as last laid out. A run that times out during a scripted test names its step and shows
  the screen too.
- A step that does not parse (an unknown key name or step, a map of two keys, a bad target) warns
  at load, naming the test and the step's number, and the test is ignored.

**Guide:** §13.

### 8.4 The user interface

The widget tree's root is one group. Its children are, in this order: the menu bar
(`menubar:`), the items of `windows:`, the items of `overlays:`, the items of `root:` (or of
`children:`), and the widgets the settings make (`windows_menu:`, `clock:`, `notifications:`).
Each frame draws, in order: a menu bar the host adds (only when the document has no `menubar:` and
has a closable window or a mounted application), the root, the document's `context_menu:`, and
the host's own windows (notifications, budgets, file pickers).

#### `menubar:`

**Schema:** `$defs/widget_list`. **When:** load step 7.

The main menu bar's menus. It becomes one menu-bar widget whose children are the list.
`menu_collapse:` applies to it. **Guide:** §5.9, §5.23.

#### `menu_collapse:`

**Schema:** `$defs/collapse`. **When:** load step 7; decided each frame.

Whether the menu bar folds its menus into one: `auto` (when they do not fit), `never` or
`always`; a flag means `auto` (true) or `never` (false). Without `menubar:` it does nothing.
**Guide:** §5.23.

#### `windows:`

**Schema:** `$defs/widget_list`. **When:** load step 7.

A list of widgets, normally windows. Nothing makes an item a window but its own type. A window with
no `pos:` is placed in a column, in document order; which window is in front is the backend's. A
click, the Windows menu or `tree.<id>.raise` raises one and gives it the focus (§6.1): a
`tree.<id>.raise` of a mounted application's window, whoever writes it, gives the focus only as §6.1
rule 2 allows (a document gives the focus with `(app-focus AS)`), and while a modal prompt shows, a
raised window comes forward behind it without the focus. A window's identity is its `id:`, else its
title; its open state, geometry and maximized state are kept at `tree.<id>.*`. **Guide:** §5.8,
§5.9.

#### `overlays:`

**Schema:** `$defs/widget_list`. **When:** load step 7.

A list of widgets drawn after `windows:`, normally windows over the scene. It is read exactly as
`windows:` is. **Guide:** §5.8.

#### `root:`

**Schema:** `$defs/widget_list`. **When:** load step 7.

Top-level widgets outside any window. They are siblings of the windows in the root group; a
backend draws them in its main area. **Guide:** §4, §5.1.

#### `children:`

**Schema:** `$defs/widget_list`. **When:** load step 7.

The same as `root:`, which it stands for. A document SHOULD NOT have both; when it does, a reader
warns, uses `root:` and ignores `children:`. **Guide:** §5.1.

#### `context_menu:`

**Schema:** `$defs/context_menu`. **When:** load step 7; drawn each frame after the tree.

The main view's own context menu: the menu a right-click on the document's background opens. A
fragment's top-level one warns and is ignored; a window or group within it may have its own.
**Guide:** §5.30, §5.28.

#### `windows_menu:`

**Schema:** `$defs/document/properties/windows_menu`. **When:** load step 7; planned again at
each tree swap.

The built-in Windows menu: `false` turns it off, and a string renames it. **Guide:** §5.9.

#### `app_menus:`

**Schema:** `$defs/document/properties/app_menus`. **When:** load step 7; planned again at each
tree swap.

Where the running applications' menus go (guide §5.25). `bar`, `true` or no value: each top-level
application is a menu of the bar, after the document's menus (the default). `false`: none (their
commands stay in *Windows > Applications*). Any other text: the title of the bar's menu that holds
them, each a submenu, where its `app_menus` entry stands, else after its items; a bar without that
menu gets one, after its menus. *Windows > Applications* is then left out. Only the outermost
document's counts. **Guide:** §5.25.

#### `clock:`

**Schema:** `$defs/flag`. **When:** load step 7.

Whether the tray shows a clock, at the menu bar's right end. (A scene's `clock:` is a different
thing: the scene's time.) **Guide:** §5.22.

#### `notifications:`

**Schema:** `$defs/document/properties/notifications`. **When:** load step 7.

Whether the tray shows the bell for the host's notification feed: `true`, `false`, or `always`
(shown even when the feed is empty). **Guide:** §5.24.

#### `main_window:`

**Schema:** `$defs/main_window`. **When:** load step 7; read and drawn each frame, before the menu
bar.

What the main window shows behind every window: `show:` is `scene` (the default), `image`, `video`,
`color`, `gradient` or `canvas`. Images and videos take a `fit:` (`cover`, `contain`, `fill`,
`tile`, `center`); a gradient takes `colors:` and an `angle:`; a canvas takes `canvas:` (below).
With `bind:`, each field is a leaf of that state subtree and the literal fields are its defaults;
`override:` (`never`, `ask`, `always`) answers an application's request to take the main window
over. The subtree's leaf `change`, with the same values (`ask` when unset), answers its request to
change what the window shows (§11.7, *Applications*, `app-set-main-window`). The bound leaf `fps`
(`1`/`0`, the user's; no literal field) shows the main view's frame rate at the main window's top
right, and `ariadne.main_window.fps` holds it, read-only, while it shows. A host draws what its
capabilities allow and shows the colour in place of the rest; a host without `ui.color` draws none
of it, and neither does a terminal that draws without colour (`--graphics mono`, or `NO_COLOR` with
graphics on auto), though it holds `ui.color`. What its capabilities allow is mirrored to
`ariadne.main_window.shows` (`scene`, `image`, `video`, `color`, `gradient`, `canvas` or `none`;
`front` while an application is in the main view; empty without the block), and how its picture
loads to `ariadne.main_window.status` (`loading`, `ready`, `failed`, or empty with no picture) and
`.error`. Only the outermost document's counts: a fragment's warns and is ignored, but for a mounted
application's `show: canvas` (below). **Guide:** §5.31.

`show: canvas` draws the display list at the leaf `canvas.bind` (a state key, as a `canvas:`'s
`bind:`, §10.3) over the colour, across the whole main window, its units mapped as a `canvas:` maps
them into its box by the leaves `canvas.view` (`x,y,w,h`, the canvas units the main window shows,
`w` and `h` above 0; the main window's px by default), `canvas.fit` (`contain`, the default, `cover`
or `fill`) and `canvas.y_up` (`1`/`0`, default `0`). Without `canvas.bind`, or on a host without
`ui.color`, the colour shows; every other host draws it, a terminal as a picture with its texts as
cells, but for one that draws without colour (above), where it draws nothing and a press reaches
none of its handlers. The block's literal `canvas:` gives the leaves' defaults (`bind`, `fit`,
`y_up`, and `view` as `[x, y, w, h]` or as a key or an expression read each frame, which a
`canvas.view` leaf overrides) and, as the document's own program and never a setting, a `canvas:`'s
`pick:`, `pointer:`, `on:`, `tooltip:` and pointer handlers (`on_click:`, `on_hover:`,
`on_hover_end:`, `on_drag_start:`, `on_drag:`, `on_drag_end:`). They run in the document's scope
with a canvas's `event`, for the pointer over no window: a press a window takes never reaches them,
and the document's `on_pointer:` still gets what they get. Its `tooltip:`, which may be a map
(§10.2), shows at the pointer while it rests there. The main view's context menu, opened over the
canvas, has the `shape` under the pointer (`""` for none) and its `cx` and `cy` in its `event`. Its
pictures' load state goes to `ariadne.main_window.status` and `.error` as a picture's does.

A mounted application's own `main_window:` is read when it says `show: canvas`: it is what the main
view shows while that application is in front (`front:`), in place of its scene where it has one.
Its `bind:` and its canvas's keys are in its scope, and its handlers run there, with no
`delegate.pointer` needed (its `on_pointer:` still needs the token). While it is in front, its
pictures' load state goes to its own `ariadne.main_window.status` and `.error`, never to the
document's.

#### `appearance:`

**Schema:** `$defs/appearance`. **When:** load step 7; resolved again, before a frame is drawn,
when a leaf of its `bind:` subtree changes, the system's mode changes or the theme catalogue
changes.

The look the document is drawn in: `theme:` (an installed theme's id; `default` when none is
given), `mode:` (`dark`, `light` or `system`; with none, the theme's first variant, dark for every
built-in), `terminal:` (`own` or `theme`), `scale:` (0.5 to 3), and overrides of single `colors:`,
`metrics:` and `fonts:`. With `bind:`, each field is a leaf of that state subtree and the literal
fields are its defaults. A literal `theme:` may also name a theme document by URI, relative to the
document or `cvc://`, never `http(s)`; it applies only while the subtree names no theme. A theme
that cannot be used is drawn as `default`, and the reason is mirrored. The look is mirrored under
`ariadne.appearance`: `theme`, `variant`, `system`, `status`, `error`, `roles.<role>`,
`contrast.<pair>`, `honours.*` and the installed `themes.<i>.*`. Only the outermost document's
counts: a fragment's warns and is ignored. A host's `--appearance` draws any document in a theme for
one run, without the user's overrides. **Design:** [ARIADNE_THEMES.md](roadmap/ARIADNE_THEMES.md)
section 4.

#### `theme:`

**Schema:** `$defs/theme`. **When:** never by the loader: `read_ui_theme` reads it.

A UI theme: colour roles for a dark and a light variant, style metrics, fonts, and optionally a look
behind the windows, terminal colours and canvas defaults. A document that holds only `meta:` and
`theme:` (and perhaps `dsl:`, which is no block, and `x-` keys) is a theme document, a lone
`<id>.ari` or a directory `<id>/theme.ari` with its media; its id is that stem or that directory's
name, 1 to 64 of `a`-`z`, `0`-`9`, `_` and `-`. In any other document the block is ignored with a
warning (`ari: this document has a <key>: block, so it is no theme document …`). The built-in
themes are `cvc://themes/default.ari`, `high_contrast.ari`, `slate.ari` and `sand.ari`; no other
theme may take their ids. A theme is read from a file or a `cvc://` URI only; any other is refused
before anything is fetched. A theme that is refused reads as `default`.

- **Read, never run.** Its values are literal: one in `theme:` that starts with `(`, or is tagged
  `!clew`, refuses the theme. `meta:`'s `min_libcvc` and `schema` gate it as they gate a document
  (§3); its `name` (the id when left out), `description`, `author`, `version` and `icons` (the
  largest is its thumbnail) describe it. The schema check's problems are warnings (§4.2).
- **Caps.** Past any of these the theme is refused: 256 KiB; 4096 YAML nodes, an alias counted as
  the copy it stands for; 64 entries in a variant's `colors:`; a string longer than 1024 bytes, in
  `theme:` or in `meta:`'s `name`, `description`, `author` or `version`; maps and lists nested
  more than 6 deep in `theme:`.
- **Paths.** Its media, fonts, icons and credited files are relative paths inside its directory.
  One that is empty or absolute, holds a `:` or a `..` part, or is a link out of the directory
  refuses the theme.
- **`base:`** names an installed theme by id. The base's values lie under the theme's own, key by
  key; the theme's `license` and `credits` are its own, never the base's. A base may build on
  another, to 4 themes under the one read: a fifth, a cycle, or a theme naming itself refuses it.
  A base that is not installed, or cannot be read, warns, and the theme goes on without it.
- **`variants:`** gives `dark:`, `light:` or both. Each variant, its bases' merged in, MUST give
  the roles `background`, `surface`, `text` and `accent`, or the theme is refused.
- **`default_variant`**, `dark` or `light`: the variant shown when the user asks for neither.
  Left out, it is the base's, else the first variant the theme gives, dark before light; a
  variant the theme lacks shows that first one too. Any other value warns and is skipped.
- **`license`** is the theme's licence, an SPDX id, read as text. **`credits`** is a list of
  `{file, author, license, source}`, one for each picture, video and font the theme carries;
  `file` is a path inside the theme. A `credits:` that is not a list, or an entry that is not a
  map, warns and is skipped.
- **`native`** (false) says that a host keeps its own look (ImGui's, tvision's) and applies only
  what the theme changes over it. Only a built-in theme may say `native: true`; any other's warns
  and is ignored. A theme built on a native theme is native.
- **`imgui:`** has one key, `colors:`: a map from an `ImGuiCol_` name, without its prefix, to a
  colour, which wins over the roles' mapping. The names are not checked. `PlotLines` and
  `PlotLinesHovered` are a `plot:`'s line and its point under the pointer; a `chart:`'s series are
  `c0` to `c7` whatever they say.
- **Warnings and errors.** A theme is also refused when it does not parse as YAML, is not a map,
  has a top-level key besides `meta:`, `theme:`, `dsl:` and `x-` keys, has a `dsl:` other than
  `sexp` or `clew`, lacks `theme:`, has a `theme:` or `variants:` that is not a map, or has a
  `base:` that is no theme id. A key it does not know, a colour that is not `#rrggbb` or
  `#rrggbbaa`, a number or flag that does not read, any other value of the wrong kind, and a
  second YAML document in the file warn and are skipped. Metrics, font sizes (6 to 72 px) and font
  weights (100 to 900) out of their range are clamped. Each warning and error starts
  `ui theme '<id>': `, or the URI before the id is known.

**Design:** [ARIADNE_THEMES.md](roadmap/ARIADNE_THEMES.md) section 3 and appendix A.

#### `front:`

**Schema:** `$defs/document/properties/front`. **When:** load step 7; read each frame.

The state key that names the application in the main view (its mount id), empty for none. It is
written by a granted `(app-request-view "main")`, by `(app-view ...)`, by the application menu's
*Show in the main view* and *Show in a window*, by a `load:`'s `view: main` and a `mounts:`
entry's `view`, and emptied by Escape held for a second. It names only an open application whose
scene the host draws, or one whose `main_window:` shows a canvas (§8.4 `main_window:`) on a host
with `ui.color`, `gl.scene` or not: any other is emptied at the next frame, the reason posted. That
application, the *front application*, has its scene drawn in the main view (its canvas, where it has
one), in place of the document's and of the main window. It takes the focus on the main view when
the user put it there, and when its own request did, only as §6.1 rule 2 allows. When it leaves with
the focus on the main view, its windows take it (§6.1, rule 4). Only the outermost document's
counts. **Guide:** §5.31, §6.8.

#### `contributes:`

**Schema:** `$defs/contributes`. **When:** load step 7 (a fragment's when it is mounted); its pages
are drawn each frame while it runs, its items with the menus they join.

What a document adds to the document that loads it. `settings:` lists pages (`page:`, `section:`,
and `children:` or a `root:` for a settings editor), drawn where that document places an
`app_settings:` widget while this one runs and holds `extend.settings`, bound in its own scope.
`menus:` lists items by the title of the menu they join, with `extend.menubar`, and
`context_menus:` items by the id of the right-click menu they join, with `extend.context_menu`;
each runs in the contributing document's scope. A document running alone lists its own pages in
its own `app_settings:` and adds its items to its own menus. **Guide:** §5.31, §6.3, §5.30.

A lower-case key under `menus:` (a letter, then letters, digits and `_`) also names a menu's `id:`
(the shell's `help` and `settings`), and with no such menu becomes a menu of the application's own,
titled by the key capitalised. A menu's items sort by `section:` (none first), then `order:`, then
as written (ARIADNE_SHELL.md 4.7).

#### `shares:`

**Schema:** `$defs/shares`. **When:** load step 7; its holes planted as each mount is drawn.

The settings the documents it loads may reach, `settings: { name: key }`: a mount holding
`access.settings` finds each at `host.settings.<name>`, read-only with `access.settings.read`. A
reader MUST refuse a key that is empty, app-root-absolute or an expression, and one at or above
a key `main_window:` reads `override`, `change` or `canvas.bind` from. **Guide:** §6.3.

### 8.5 The scene

These blocks are read in load step 9 and realized in start step 8, by a host that draws scenes.
§9 gives what a scene holds and means.

#### `scene:`

**Schema:** `$defs/scene`. **When:** load step 9; start step 8.

The document's main scene: its nodes, lights, cameras, animations, environment, labels, main
view, shadows, chrome, background, clock, physics, world and wind. A viewport with no `scene:`
draws it. A mounted document's `scene:` and `scenes:` are its own, realized in its scope. A host
that draws no mounted scenes:

- runs a `load:` module without them and warns. On a host without `gl.scene`, a module whose
  `requires:` lists `gl.scene` as optional gets only that entry's warning (§5.1).
- refuses a `mounts:` entry that has either, naming `gl.scene` (on a host that draws only its own
  document's scene, naming the mounted scene), unless the entry's `requires:` lists `gl.scene` as
  optional. Such an entry opens without them, as a `load:` module runs, and its scene window is
  not shown.

**Guide:** §5.4, §5.18.

#### `scenes:`

**Schema:** `$defs/document/properties/scenes`. **When:** load step 9; start step 8.

More scenes, each with the keys of `scene:` and a name. A viewport's `scene: <name>` draws one.
Each lives under `<prefix>.scenes.<name>`. An entry with no name warns and is dropped. A document
MAY have `scenes:` and no `scene:`; its main view is then empty. **Guide:** §5.18.

#### `assets:`

**Schema:** `$defs/document/properties/assets`. **When:** load step 9.

Meshes loaded once and shared by every scene: `id: {source, fit, …}`, used by a node's
`source: {asset: id}`. Paths resolve against the document's directory. A fragment's `assets:` are
its own scenes', and its paths resolve against its own directory. **Guide:** §5.18.

#### `prototypes:`

**Schema:** `$defs/document/properties/prototypes`. **When:** load step 9.

Node trees, by name, that a node's `use:` stands for, with `{name}` args. Each `use:` is a level
toward the scene's nesting limit (§4.5). The schema checks a prototype's `args:` only; its body is
checked where it is used. A fragment's `prototypes:` are its own: its nodes' `use:` finds its
prototypes and not the document's, and the document's nodes never find a fragment's.
**Guide:** §5.18.

### 8.6 Host blocks

These keys belong to hosts (§4.6). The schema knows them so that a document using them is valid;
each means something only to the host that reads it.

#### `needs:`

**Schema:** `$defs/strings`. **When:** when the fragment is mounted.

A fragment's own: the `link:` holes it expects its mount to grant. In a document run on its own
it has no effect. **Guide:** §7.4.

#### `catalog:`

**Schema:** `$defs/document/properties/catalog`. **When:** never, by the loader.

Tooling data, such as the component library's index (`INDEX.ari`). It is not a widget tree, and
a reader ignores it. **Guide:** §6.5.

#### `collections:`

**Schema:** `$defs/document/properties/collections`. **When:** never, by the loader.

Tooling data in the component library's top index: a list of maps, one per collection (a
subdirectory with an `INDEX.ari` of its own). A reader ignores it. **Guide:** §6.5.

#### `moved:`

**Schema:** `$defs/document/properties/moved`. **When:** never, by the loader.

Tooling data in the component library's top index: a list of maps, one per forwarder left at the
old path of a component that moved into a collection. A reader ignores it. **Guide:** §6.5.

#### `python:`

**Schema:** `$defs/document/properties/python`. **When:** load step 12, by a scripting host.

Python for a scripting host (`arix`, `ariglx`): the code as a string, or a map. A reader with no
Python host warns that the document runs without it. A fragment that has `python:` and is mounted
sandboxed, as a `file:` or `remote:` principal or by a sandboxed document (§4.4), refuses the
mount on every host, right after its version gate (§3) and before the rest of it is read: a
`load:` warns and is an empty group, and a `mounts:` entry is refused. **Guide:** §9.6.

#### `wasm:`

**Schema:** `$defs/document/properties/wasm`. **When:** load step 12, by a scripting host.

A WebAssembly module for a scripting host: its path, or a map with `module:`. A reader with no
WebAssembly host warns. **Guide:** §9.6.

#### `server:`

**Schema:** `$defs/document/properties/server`. **When:** load step 12, by the relay.

What the relay that runs the document (`arisrv --doc`) provides; a bare `server:` asks for
nothing. A reader that is not a relay warns.

`arisrvx`, the relay with a Python program beside it (guide §9.8), lets its program decide which
byte streams (§11.7, *Byte streams*) it carries, with two hooks on the program's `Host`:

- **`@host.stream_admit`**, `fn(principal, from_pid, to_pid, tag)`, sync or async, is asked about
  each open the relay's own checks let through: both ends joined in its room, the opener within
  its limits. The open waits for the answer. `principal` is the opener's, as `host.authenticate`
  gave it, or `{"id": from_pid, "roles": []}` without that hook; `tag` is the opener's `tag`, `""`
  without one.
- `True`, or a dict with `"allow": True`, admits the stream. The dict's `rate`, an int from 0 to
  2^40, caps it at that many bytes a second (0, or none: no cap). The relay passes the receiver's
  credit on to the opener no faster, at most a second's worth at once; the credit that carries
  the encryption handshake goes whole, and counts against the cap.
- `False`, `None`, or a dict without `"allow": True` refuses it, with the dict's `reason`, a
  string, or else `the relay's program refused it`. A dict with another key or a value of the
  wrong type, any other answer, a raise, or an async hook not done in `--auth-timeout` seconds
  (5 by default) refuses it with `the relay's program could not judge it`. The relay refuses an
  open still unanswered a second past `--auth-timeout`.
- A refusal is the relay's: `refused`, as the open comes, so the opener's one retry asks again.
  The receiver hears nothing of it. An admitted open is checked against the room again before it
  is forwarded.
- Without the hook, the relay's own checks decide. Once the program has stopped, every open is
  refused. A call room's streams are neither asked about nor reported.
- **`@host.stream_closed`**, `fn(stream_id, from_pid, to_pid, nbytes, code)`, sync or async, is
  told once of each stream the relay forwarded, as it ends: its handle, its ends, the data bytes
  the relay passed to the receiver as they crossed it (an encrypted stream's with their overhead),
  and how it ended (§11.7, *Byte streams*). Data still queued for the receiver when a stream ends
  any way but by its opener's close is dropped and not counted. An open refused, or taken back
  while it waited, is not a stream. The hook's value is ignored, and its raise is logged.
- A later declaration of either hook replaces the earlier one.

**Guide:** §9.7, §9.8.8.

#### `relay:`

**Schema:** `$defs/document/properties/relay`. **When:** load step 12, by a host that joins a
relay.

The relay to join: its URL, or a map of `url`, `room`, `token` or `password`, `ca`, `subscribe`,
`optional` and `entities`. Any other key but an extension key (§2.4), or both `token` and
`password`, is an error. A reader that does not join relays warns. A document mounted as an
application (a `mounts:` entry) has its own joined as it opens, before its `init:`, through a
connection its principal may share, and left as it closes; a `load:` module's is not joined, and the
reader warns.

- **The URL** is the block's `url:`, or the host's own (`--relay URL`) over it. A block may name
  none and leave it to the host. It is `grpc://host:port`, `grpcs://host:port`,
  `ws://host[:port][/path]` or `wss://host[:port][/path]`; a browser page dials only the last two.
- **TLS.** For `grpcs://` and `wss://` the relay's certificate must chain to `ca`'s certificates
  when the block or the host (`--relay-ca FILE`) gives them, and to default roots when neither
  does: gRPC's for `grpcs://`, and for `wss://` the system's, which the host's `https://` requests
  use (a browser page's own). It must name the URL's host or address. A certificate that does not
  is a relay that could not be reached, with the reason after the URL, as in `could not reach
  wss://relay.example/relay-ws: the relay's certificate failed verification: ...`. A `ca` (or
  `--relay-ca`) that can't be read or is empty is an error. A host that cannot verify against
  the given CA alone fails the dial the same way, and never verifies against default roots in
  its place. A host that cannot dial `wss://` at all refuses such a URL as malformed, and its
  capability `relay.wss` (§11.9) does not hold.
- **The join** is made at the load, before `init:` runs, except when it waits for a credential's
  token (`token: credential:NAME` or `oidc:NAME`), or the host cannot wait (a browser page): those
  are begun at the load and made from the frames.
- **`optional`** is a flag (§2.2), false when left out. It says whether the document can run
  without its relay:
  - Not optional: no URL from the block or the host, or a join made at the load that fails (the
    relay does not answer, turns the host away, or admits no such room in time), is an error, and
    the document does not run.
  - Optional, and no URL: the host warns once (`relay: no URL given: running without a relay`)
    and runs the document without a relay.
  - Optional, and a join that fails: the host warns and runs the document, and dials the relay
    again from the frames, after 1 s and then twice as long each time up to 30 s, until it joins.
  - A malformed block (an unknown key, a URL of no scheme the host dials, a token it cannot read)
    is an error either way.
- **`entities`** is a flag (§2.2), false when left out. True, a host that draws a 3D view (`arigl`
  and `ariglx` in a window, in the browser, or drawing offscreen) draws the vehicles that the
  relay's own document runs (`arisrv --doc` with a `world:`), as the relay moves them, without
  joining the room: the host has no avatar there and is in no roster.
  - A vehicle is the node `entity_<id>` in the main scene. Past 32 of them, 8 keep a node of their
    own (the one the main camera follows, then the nearest), and the rest are drawn together under
    `room_entities`. A vehicle's own node carries the view tags `entities` and `team<N>` (`team0`
    when its world sets no team), which `show:`, `hide:`, `override:` and `main_view:` take (§9.1,
    §9.7, §10.4). Those drawn together carry none, so every view draws them.
  - `entity:<name>` names the vehicle's node by its name, whatever id the relay gives it, as the
    node a camera's `track:` follows. Of two with one name, the lower id has it. It finds nothing
    while the vehicle has no node of its own.
  - Names, teams and looks are read from the room's `conf.rooms.<room>.entities`. A relay program's
    read scope that leaves that out leaves them unnamed, in `team0` and in one colour.
  - None is drawn while the relay is not joined, while a world link (§11.7, *Relay links*) is open,
    or in `arigl`'s conference mode, which does not join the block's relay.
  - A host that draws no 3D view joins, and says once that it draws none. A mounted application's
    block joins, and a note says that `entities:` is for the document's own.
- **While no relay is joined**, the room verbs raise as they do once a joined relay is lost:
  `room-call` and `room-run` (§11.7, *Relay calls*) and the stream verbs with `unavailable`.
- **`relay.status`**, under the document's root (`<scope>.relay.status` for a mounted
  application), says where the join stands. It is set at the load, before `init:` runs, and then
  as it changes. Its values:
  - `joined`: the relay admitted the host, and the room verbs reach it. A join made at the load
    (with a token or with no token) is `joined` before `init:`. If it fails, the document does
    not run, unless its block is optional (`unreachable: …`).
  - `dialing`: a join is under way. A join begun at the load (a credential's, or any in a
    browser page) is `dialing` before `init:`: a relay is coming.
  - `waiting for credential NAME (…)`: the join waits for credential NAME to hold a token (a
    sign-in the document starts), and dials once it does: a relay is coming.
  - `none`: an optional block with no URL. Nothing is dialed: no relay is coming.
  - `unreachable: <why>`: an optional block whose join failed and has not been made since, as
    in `unreachable: could not reach grpc://127.0.0.1:9`. The host dials it again, after 1 s and
    then twice as long each time up to 30 s; whether a relay comes is not known.
  - `lost; dialing again (<why>)`: a joined relay was lost, and is dialed again the same way.

  A document sees `joined`, `dialing`, `none` or `unreachable: …` before its `init:`. A mounted
  application that shares a connection already open sees where that connection stands, which
  may be any of these. `relay.joins` counts the joins: 0 before the first, 1 after it, 2 after
  a reconnect.

**Guide:** §9.8.3.

#### `world:`

**Schema:** `$defs/world_block`, with `$defs/world_archetype`, `world_policy`, `world_energy`,
`world_controller` and `world_policy_override`. **When:** load step 12 keeps it for the host,
which reads it at start step 8, before the scene is realized; a relay reads it as it starts.

The world's rules: the avatars a participant may be, the policy they move and spend under, the
controllers that walk them, the vehicles the world offers, the people and vehicles it starts with,
and where everyone starts. A bare `world:` sets none, and any other value that is not a map is an
error. Each key left out keeps its default, given below in parentheses. Lengths are in m, speeds
in m/s, masses in kg, forces in N, powers in W, energies in J, and headings in degrees from +x,
counter-clockwise.

- **Who reads it.** A host that runs the scene's physics world (§9.11) spawns the block's
  vehicles, people and spawn points into it; a scene with no physics world has none of them.
  When the block has `avatars:`, the host keeps its rules for a user it walks in the world. A
  relay that runs the document (`arisrv --doc`) makes the rules its room's: every holon, the
  relay's and each client's, runs under `avatars:` and `controllers:`, and the relay starts its
  joiners by `spawns:`. A host that reads no `world:` ignores it silently.
- **A fragment's** is read with its scene, on a host that reads `world:`: its vehicles, people and
  spawn points are applied to that scene, as the document's are to its own. Its `avatars:` and
  `controllers:` set no rules.
- **Warnings and errors.** A key the block does not know, at any level, warns and is ignored, and
  so does `avatars: catalog:`, which is not read yet. What cannot run is an error: a value of the
  wrong kind, a number outside its range, an id repeated or malformed, a name the block does not
  define (an archetype's controller or vehicle, a start's archetype), or a kernel the host does
  not run. A host warns (`ari: world: …`) and takes none of the block; a relay does not start.
  Each flag in the block is a flag (§2.2).
- **`avatars:`** is a map of:
  - `archetypes:`, the avatars a participant may be: a map by id (a state name), which replaces
    the default list, one `person`. Each has `body:` (`mass` 70 kg, `width` 0.5 m, `height`
    1.7 m, `density` 985 kg/m³, each above 0); `controllers:`, an id or a list, the first the
    avatar's (`walker@2`); `vehicle:`, a vehicle archetype's id, for an avatar that drives that
    vehicle for good and has no body or skin; and `skin:`, for a `humanoid@1` person drawn as a
    character, an SKN file's name or `{file, texture}`. The first archetype that is not a vehicle
    is every avatar's until its participant picks another.
  - `policy:`, what every avatar moves and spends under: `max_speed` (4 m/s), the fastest an
    intent may ask an avatar to move horizontally; `allow_vertical` (false), whether it may ask
    to move vertically; and `energy:` (below).
  - `shared_reserve:`, the store every battery refills from: `enabled` (true), `capacity`
    (600000 J), `regen` (1500 W), what it regains of its own, and `start` (600000 J, at most
    `capacity`), what it holds when made or turned on. Once a tick each battery asks for its
    refill; while the store holds that much each gets all it asked, else each the same share of
    it. Off, each battery refills from nowhere at its own rate.
  - `start:`, the people the world starts with (below).
- **`energy:`**, under `avatars: policy:`, is what each avatar's battery holds and spends. Each
  number is 0 or more.
  - `enabled` (true). Off, only `force_max` limits a push, and the battery stays full.
  - `force_max` (840 N), the most the legs push with; `power_max` (1200 W), the most an avatar
    draws; `reserve_max` (30000 J), a full battery.
  - `refill_rest` (400 W), `refill_walk` (300 W), `refill_run` (100 W) and `refill_exhausted`
    (300 W): what refills the battery, by what the avatar is doing. It rests under 0.1 m/s, runs
    more than 5% past its controller's `walk_speed` (a robot by its last command), and walks
    between; it is exhausted from when its battery runs out until `recover_fraction` of it has
    refilled. `power_rest` sets each `refill_*` the same map leaves out.
  - `transport_cost` (0.2) and `run_cost` (0.4): carrying the body costs c·m·g·|v| W, v its
    horizontal speed, where c is `transport_cost` up to the controller's `walk_speed`, rises in
    a straight line to `run_cost` at its `run_speed`, and is `run_cost` beyond. A `run_cost`
    below `transport_cost` is taken as `transport_cost`.
  - `empty` (`rest`): `rest` slows an avatar whose battery is empty to what `refill_exhausted`
    carries; `stop` stops it speeding up until `recover_fraction` (0.25, from 0 to 1) of the
    battery has refilled. A `humanoid@1` robot stops either way.
- **`controllers:`** is a map by id, `<kernel>@<version>` (no `.` or space), which adds to the
  defaults `walker@1` and `walker@2`, or replaces the one of its id. A controller is given whole:
  what it leaves out is its kernel's default. Its keys are `kernel` (the id's part before `@`),
  `version` (a whole number from 1: the id's part after `@`, else 1), `params:` and `policy:`;
  an empty value is its kernel with the defaults. This version runs `walker@1`, `walker@2` and
  `humanoid@1`.
  - `params:` is a map of numbers by state name; a name its kernel does not read does nothing. A
    walker's `walk_speed` (2 m/s) is what the walk keys ask for, its `run_speed` (4 m/s) what
    they ask with the run key held, each 0 or more, and its `jump_speed` 4 m/s. An intent faster
    than `walk_speed` is a run.
  - `walker@2` also swims: `wade_depth` (0.3 m) below `swim_depth` (1.2 m), `wade_slow` (0.6, at
    most 1), `swim_speed` (1 m/s), `swim_sprint` (1.8 m/s), `swim_force` (300 N), `dive_speed`
    (0.8 m/s), `climb_height` (0.6 m) and `swim_cost` (0.8), each 0 or more.
  - `humanoid@1` walks a robot: `max_vx` (1 m/s, above 0 and at most 1), `max_vy` (0.5 m/s, from
    0 to 0.5), `max_wz` (1 rad/s, from 0 to 1), `k_yaw` (2, above 0), `walk_speed` (within
    `max_vx`), `run_speed` (its `max_vx`), `charge` (its battery pays its motors' draw
    unless 0), `walk_policy` (0, unitree_rl_gym's walking network, for flat ground; 1, the one
    trained over rough and sloped ground; 2, that one swinging its arms as it walks:
    docs/MUJOCO.md) and `get_up` (0 s, from 0 to 600: how
    long a fallen robot tries to get up with the get-up network before it stands again where it
    fell; 0 stands it again at once).
  - `policy:` is the controller's own, over `avatars: policy:`: any of that map's keys, and any
    of `energy:`'s with `power_rest`. A key it leaves out, or gives as `~`, is the room's;
    `policy: ~` and `energy: ~` give back all of theirs. Its avatars move and spend under it, and
    it is checked as the room's is. Its `max_speed` caps `walk_speed` and `run_speed`.
- **`avatars: start:`** is a list of people the world runs, each a body like a participant's. An
  entry's keys:
  - `archetype`, a person's (the first person when left out; a vehicle's is an error); `count`
    (1, up to 256), named `name` (`name 1`, `name 2`, … when more than one); `team` (0, a whole
    number); `color`, `[r, g, b]` each from 0 to 1 (the team's).
  - `driver`: `nav@1` (the default), a navigator that walks it, or `none`, which stands it where
    it starts. `policy`: the navigator's, `builtin` (the default) or a `.cvcnav` file's path.
  - `speed` (1.4 m/s): its pace, above 0 and at most its controller's `max_speed`.
  - `at` (`[x, y]`) and `heading`: where it starts, else a free point drawn from `seed` (0, a
    whole number from 0).
  - `goal` (`[x, y]`): it walks there and stays. `route`, a list of `[x, y]`: it walks along it,
    and with `loop` (false) back to the first point and round again; a `loop` without a `route`
    warns. Both are an error; with neither, it wanders from one free point to the next. A point
    is reached within `reach` (1 m, above 0).

  The same document, ground and seed give the same people, starts and goals everywhere. Writing
  `people.<name>.goal` (`people.n<id>.goal` for a name that is no state name) as `"x, y"` sends
  that person there.
- **`vehicles:`** is a map, or null for none; any other value is an error.
  - `archetypes:`, the vehicles the world offers, none by default: a map by id (a state name).
    Each has `plant` (`jolt`; `kinematic`, `dynamic`, `dynamic4w`, or `dynamicboat`, a boat on
    the world's water; `dynamic:<preset>`, `dynamic4w:<preset>` and `dynamicboat:<preset>` name
    its preset too); `vehicle` (`humvee`), a preset, `humvee` or `roboracer` (a boat's `launch`,
    `jonboat` or `tactical`), or a map of `preset` with `mass`, `max_speed`, `max_accel`,
    `max_decel` and `max_steer` over it (a boat's `mass` and `max_speed`), each above 0
    (`max_speed` 0 or more); `look`, how it is drawn; `ranges`, `{mass: [lo, hi], max_speed:
    [lo, hi]}` with 0 < lo ≤ hi, what a spawn may set; `controllers` (`[nav@1, none]`), what may
    drive it, the first a spawn's default; `drivable` (false), whether a participant within
    `reach` (3 m) of its chassis may get in and drive it; `controls`, `car` or `boat` (by its
    plant); and `nav`, a navigator of its own: `goal_radius` and `range` (above 0), `fov`
    (degrees, above 0 and up to 360), `rays` and `sense_every` (whole numbers from 1 to 4096),
    each the world's when left out.
  - A vehicle's controller is `nav@1`, the navigator; `none`, which holds it still; `external`,
    its intent keys alone; or `pose`, whose pose keys place it while no plant integrates it.
  - `intents:` and `poses:` are state paths (a leading `/` for one outside the document's root):
    `<path>.<id or name>.intent.*` steers an entity, and `<path>.<key>.pose.*` and
    `<path>.poses` place the `pose` ones, beside their own keys; a `poses:` entry naming an
    archetype spawns one.
  - `start:` lists the vehicles the world starts with, spawned when its vehicles are made. An
    entry names its `archetype`, one `archetypes:` defines; `count` (1, up to 256); `name`
    (`name 1`, `name 2`, … when more than one); `team` (0); `controller` and `plant` (the
    archetype's); `policy`, its navigator's; and `at` (`[x, y]`, its rear axle) and `heading`
    (toward its goal), else a free point or a spawn point.
  - An entry with `fleet:` (a state name, once in the list) is a fleet: up to 4096 vehicles laid
    out together once the world's grid exists, never by `at` and never on `controller: pose`.
    Its own keys, which warn on another entry and are ignored there (a `plant:` list there gives
    its first): `spawn` (`scattered`; `opposed` or `points`), `seed` (0, a whole number from 0),
    `rally` (a count from 1 to 64, or `{count, assign: latitude}`), `colors` (`hsv` with rally
    points, else `spawn`), `keys` (`summary`; `all`), `sense` (the world's; `known` or `fog`),
    `belief` (`shared`; `grouped` or `private`), `metric` (`policy`; `trained` or `vehicle`),
    `policy` (`trained`) or a map (`{uri, path, sha256}` or `{data}`), `plant` as a list its
    vehicles cycle over or a map by team, `collide` (false), and `righting` (false): true, or a
    number of seconds (2 for true), sets a Jolt vehicle that has lain on its side or roof that
    long back on its wheels.
- **`spawns:`** is a map of:
  - `policy` (`random`): how a spawn without a place of its own takes a point, `fixed` (the
    first that matches), `random`, `round_robin` or `nearest_free` (the first matching point
    that is free), its draw and its cursor kept per `scope` (`team`; `archetype` or `all`).
  - `ford_depth` (0.3 m), `keel_clearance` (0.3 m) and `shore_clearance` (0 m), each 0 or more:
    a land vehicle starts where still water is no deeper than `ford_depth`; a boat where there
    is its draft and `keel_clearance` of water, and open water for half its hull's length and
    `shore_clearance` round it.
  - `near` (true): whether a joiner handed over from this document's world may start where it
    stood there.
  - `points`: a list of `{at: [x, y], heading, team, archetype, world}`, `at` required:
    `heading` (0), `team` (-1, any), `archetype` (any; `avatar`, or an avatar archetype's id,
    makes it an avatar's only), `world` (every one of the scene's worlds). A point tagged with
    an archetype serves it where its medium allows; an untagged one serves the avatars, and the
    vehicles whose medium it is on.

  On a relay, a joiner starts at a point by the policy, facing its heading. A joiner handed over
  from the same document's world has its host write `participants.<pid>.spawn_near.{x, y,
  heading, sha256}` in the room before it joins; the relay starts it there when `near` is true
  and its own world comes from the document of that SHA-256, else at a point.
- **Its keys**, under the document's root, are the world's, but for the inputs named, which a
  program writes:
  - `vehicles`: `status`, `count`, the catalog (`archetypes.*`), `selection.*`, `spawn.status`
    and `spawn.last`. Inputs: `selected`; `spawn.*` (`name`, `team`, `color`, `color2`,
    `metadata`, `controller`, `plant`, `policy`, `policy_sha256`, `mass`, `mass_t`,
    `max_speed`, `max_speed_t`, `at`, `count`) and `spawn.request`; `remove.id` and
    `remove.request`; `clear.request`; `sense`; `avoid`; `watch`; and `pick.at` with
    `pick.fleet`, answered in `pick.id` and counted in `pick.rev`.
  - `vehicles.fleets.<fleet>`: `tick`, `bounds`, `ids` (its vehicles' entity ids in member
    order, joined by `,`), `count`, `placed`, `arrived`, `teams`, `seed`, `status`, `drives`,
    `planes`, `plans`, and `rally.count` with `rally.<t>.{x, y, color}`. Inputs:
    `restart.request`, `reseed.request`, `size` (1 to 256), `policy`, `collide`, `righting`,
    `righting_after`, `sense`, `belief`, `plant`, `metric`, and `rally.<t>.x` and `.y`.
    `vehicles.fleets.names` lists the fleets.
  - `entities`: each entity's state, `ids`, `count`, `summary` and `rev`. Inputs:
    `<id>.intent.{mode, steer, accel, weight}`, `<id>.force.{x, y, steer}`,
    `<id>.pose.{x, y, z, heading, pitch, roll, speed, steer, t, ref, matrix}`, and the packed
    `poses`.
  - `spawns`: the points of the world that is on (`ids`, `count`, `summary`,
    `points.<id>.{x, y, heading, team, archetype, world, free, medium}`), `suggestions.*`,
    `policy`, `scope`, `status` and `rev`. Inputs: `policy`, `scope`, `tool`, `heading`,
    `tag.team`, `tag.archetype`, `suggest.{count, spacing, request}`, `accept.request`,
    `clear.request`, and `pick.*`.
  - `people.<name>.goal`, above.

**Guide:** §5.4, §9.7, §9.8.10.

## 9. The scene

A scene is the value of `scene:` or of one `scenes:` entry (§8.5): a tree of nodes, and the
lights, cameras, animations and settings that go with it. This section says what each part means.
It applies to a reader that draws scenes, except where it says otherwise: a reader that does not
draw scenes MAY still run the scene's physics world (§9.11).

**Schema:** `$defs/scene` (a `scenes:` entry: `$defs/scene_entry`). **When:** parsed in load
step 9; realized in start step 8; brought up to date each frame.

**Realizing.** A reader realizes a scene in this order:

1. The scene's wind keys are seeded (§9.11).
2. The nodes, in document order, each before its children (§9.1).
3. The physics world and its bodies, once every node exists (§9.11).
4. The lights, so that a rig can frame what the nodes drew (§9.7).
5. Shadows and chrome (§9.7).
6. The animations, each set to where it starts, playing or not (§9.10).
7. The environment (§9.4).

The host then frames the main view's camera on what the scene drew, applies a `cameras:` entry
named `main`, and sets the scene's background (§9.7).

**Each frame**, before the scene is drawn, a reader brings it up to date with the state tree. It
counts each repeated node again (§9.9), draws again each data node whose dataset changed (§9.3),
follows each bound `visible:`, `opacity:` and clip offset, advances the scene clock and steps the
physics world (§9.10, §9.11), moves each animation's playhead (§9.10), and chooses each
level-of-detail ladder's rung (§9.12).

**`scenes:` entries.** Each entry is a scene of its own, read as `scene:` is, with these
differences:

- Its state is under `<scope>.scenes.<name>`: its nodes at
  `scenes.<name>.graphics.root.children.<id>`, its named cameras at
  `scenes.<name>.viewers.<id>.camera`, its physics telemetry at `scenes.<name>.physics`.
- Its nodes' binds, its animations' keys, its clock's keys and its wind's keys resolve in the
  document's scope, as the main scene's do.
- It shares the document's `assets:` and `prototypes:`.
- It is drawn only by the viewports that name it, with its own lights, shadows and background.
  Without `background:` it takes the main view's. libcvc draws no chrome in it unless it says
  `chrome: true`.
- An entry whose name an earlier entry has warns, and the earlier entry is used.

The guide's §5.4 and §5.18 explain the scene with examples.

### 9.1 The node tree

`nodes:` is a list of nodes (`$defs/node`). Each node is a map. Its id is its `node:`, or else its
`id:`. Its `type:` is a built-in type (§9.5) or a custom type (§9.6); a node with no `type:` is a
`geometry` node. A node's `children:` are nodes under it.

**State.** A realized node is a state subtree. A top-level node is at
`<scope>.graphics.root.children.<id>`, and a child at `<parent>.children.<id>`, where `<scope>` is
the document's scope (§7.2). The subtree holds at least these keys, and a program, a script or a
host hides or moves the node by writing them:

- `visible`: `1` or `0`.
- `position`, `rotation` and `scale`: three numbers joined by commas (§9.2).
- `matrix`: a transform as 16 numbers joined by commas, row by row (§9.2).

A reader MAY keep more keys there; a custom type keeps its own (§9.6). A document SHOULD give
siblings distinct ids. Of two top-level nodes with one id, libcvc draws the later.

**A node that cannot be realized** (an unreadable source, an unknown type, a realizer that
declines) warns, naming the node, and is left out. Its children are left out with it.

**`visible:`** is one of:

- `true` or `false`, as written: the node's visibility, written once;
- any other scalar: a state key, resolved by the bind rule (§7.1);
- `{bind, default}`: that key, and the visibility while it is unset (`default` is a flag; `true`
  when left out).

A bound node follows its key each frame. The key is read without being seeded, so the widget that
owns it seeds it; until then the node takes its default. A value is read as a flag (§2.2), a
number other than 0 is `true`, and any other value is the default. A hidden node hides its whole
subtree.

**`tags:`** (a list, or one string) are the node's view tags. A viewport that names tags in its
`show:` or `hide:` draws a tagged node only where they allow it; an untagged node is in every view.
Tags hold for the node's subtree, so a child under a tagged parent is drawn only where the parent's
tags allow it as well as its own. A view leaves a tagged node out when one of its tags is in
`hide:`, or when `show:` is non-empty and none of its tags is in it. The main view draws every node
unless the scene's `main_view:` says otherwise (§9.7).

**`casts_shadow: false`** makes the node and everything below it receive shadows but cast none.

**`clip:`** cuts the node and its subtree, on top of any ancestor's clip. Each plane is in the
node's own coordinates, before its `transform:`, so the clip moves with the node.

- `box:` (`[minx, miny, minz, maxx, maxy, maxz]` or `{min, max}`) keeps its inside. A box with a
  min past its max on an axis warns and is ignored.
- `planes:` each keep the side `normal` points into, through `origin`. A plane with a zero normal
  warns and is ignored. `offset:` slides the plane along its unit normal: a number, a state key,
  or `{bind, default}`. A bound offset is read without being seeded, and followed each frame.
- `children: true` also clips everything below the node to the node's own bounds. The node itself
  is not clipped by it.

A renderer honours a few planes, the node's own first, then its parent's. libcvc's honours 6 on a
mesh and 8 on a volume, and VTK's low-memory mapper none; a node clipped past what its renderer
honours warns.

**Nesting.** Each node, and each `use:` of a prototype, is a level toward the scene's limit of 256
levels (§4.5).

**Guide:** §5.4, §5.18.

### 9.2 Transforms

A node's `transform: {position, rotation, scale}` places it in its parent's frame, or the scene's
for a top-level node. Each key is optional.

- `position` is `[x, y, z]` in the parent's units. Default `[0, 0, 0]`.
- `rotation` is `[rx, ry, rz]` in degrees, about the parent's axes, applied x first, then y, then
  z: as a matrix on column vectors, R = Rz(rz) Ry(ry) Rx(rx). A positive angle turns
  counter-clockwise seen from the axis's positive end, so `[0, 0, 90]` takes +x to +y. Default
  `[0, 0, 0]`.
- `scale` is one number (the same on each axis) or `[sx, sy, sz]`, along the node's own axes,
  before the rotation. Default 1.

A point p of the node lands at `position + R S p` in its parent's frame, where S is the scale. A
child's transform composes with its parent's world transform.

**The pose keys.** A program, a script or a host moves a node by writing its keys (§9.1).

- `position`, `rotation` and `scale` take three numbers joined by commas, in the units and order
  above. A new `rotation` keeps the node's scale, and a new `scale` keeps its rotation. A value
  that is not three numbers is ignored.
- `matrix` takes 16 numbers joined by commas, row by row, and sets the pose exactly, so an outside
  simulation can give any orientation without Euler angles. A `rotation` or `scale` written after
  it keeps the rest of that matrix: the lengths of its columns are the scale (the last one negative
  when the matrix mirrors), and what is left is the rotation. A value that is not 16 numbers is
  ignored.

The keys are inputs. A reader need not rewrite `matrix` when one of the other three changes, nor
those three when `matrix` changes, so a program SHOULD NOT read a node's pose from `matrix`.

A body in the physics world (§9.11) and an animation track (§9.10) move a node through the same
pose.

**`fit:`** stands a mesh the node reads from a file on the ground, before its transform:

1. `up:` (`x`, `y` or `z`; default `z`) is the mesh's own up axis, turned to +z. `flip: true` then
   turns it upside down.
2. The mesh is centred in x and y, its lowest point is put at z = 0, and it is scaled so that its
   largest extent is `height` (default 1).

`fit:` applies to a mesh from a file, an asset (§9.3), a mesh an SDF is computed from, and the
model a clip poses (§9.10). On a primitive or a heightfield it warns and is ignored.

**Guide:** §5.4.

### 9.3 Sources

A node's `source:` (`$defs/source`) says what it draws. A source map SHOULD name one kind of
source. When it names several, a reader takes the first in this order: `asset`, `plane`, `box`,
`sphere`, `sdf`, `heightfield` (or `terrain`), `data`, then `uri` (or `file`).

**Files and URIs.** `source: <uri>`, `{uri: <uri>}` or `{file: <uri>}` names a file: a mesh for a
`geometry` node, a volume for the volume types. It resolves as §4.4 says: a relative path against
the document's directory. A reader MAY then try the working directory when no file is there. A
source that cannot be resolved or read warns, and the node is left out.

**Files in packages.** A node's `source:` file, an asset's, an `sdf:`'s `mesh` and a `material:`'s
`texture` (§9.4) MAY be `cvcpkg://ORG/NAME[@VERSION]/PATH`: the file at PATH in the archive of the
cvcpkg data package ORG/NAME, of that VERSION or else the newest. ORG is required.

- The reader fetches the package as it does a `data:` entry's (§8.3): from the registry (libcvc:
  `https://cvcpkg.org`, unless the host names another), its size and SHA-256 checked against the
  registry's. A package is fetched once for every file named in it. One that cannot be had (the
  network off, no such build, a size or SHA-256 that does not match) stays failed for the run.
- A PATH that climbs out of the archive (absolute, or above its top once `.` and `..` are taken
  out) is refused, and so is one the package does not hold. A file refused, or in a package that
  failed, cannot be read: the node is left out, or drawn without its texture, with a warning.
- At realize the reader waits for the package (libcvc: up to 120 s). A reader that cannot wait
  there (libcvc in a browser) reads the file only if its package is in already; otherwise the node
  is drawn without it, with a warning, and does not read it again. A `lod:` rung made later waits
  for the packages of its `source:` files and textures without holding up a frame (§9.12).
- The package comes over the host's network, under the host's policy: the `net` capability
  (§11.9) must hold and the registry's origin be allowed. A document that cannot do without such a
  file SHOULD list `net` in `requires:`.
- A custom type that reads `source: {file}` MAY take one too. Of libcvc's, `volume_slice` and
  `contour_lab` do, and a `contour_lab` reads the files its format reads beside its file from the
  same package; `mesh_lab` and `fe_lab` do not.

**Primitives.** A `geometry` node can draw a shape with no file:

- `plane: {size}` (or `plane: <size>`): a flat square of that edge (default 1) at z = 0, centred
  on the origin, its normals up. UV (0, 0) is its -x, -y corner.
- `box: {size}` (or `box: <edge>`, or `box: [x, y, z]`): a box centred on the origin, `size` its
  edge or its three edges (default 1).
- `sphere: {radius}` (or `sphere: <radius>`): a sphere about the origin (default radius 0.5).

**Heightfields.** `heightfield:` is a grid in x and y, `size` on an edge (default 1) and
`resolution` vertices along it (default 64), centred on the origin and displaced in z by the sum of
its `layers:`. A `dome` layer is a Gaussian bump at the centre (`amplitude`, `radius`); a `wave`
layer a travelling sine (`amplitude`, `wavelength`, `direction`, `phase`). `colors:` are height
bands, tested in order: a vertex takes the colour of the first band whose `max_height` (or `below`)
is at or above it, and the node is then drawn in its vertices' colours. With `generator:` the ground
comes first from a terrain generator (`fbm`, `dem` with `file:`, or one the host registered) with
its `seed`, `amp`, `water_level` and `preset`, and the layers add on top. `terrain:` is the same
source with the generator `fbm`, the size 1200 and one vertex per 5 m (at most 2049) by default. A
heightfield is the ground other nodes stand on (`ground:` in a custom type, §9.6) and the terrain a
body on it collides with (§9.11).

**Volumes from meshes.** `sdf: {mesh, dim, algorithm}` gives a `volren`, `volslice` or
`volume_slice` node a volume: the signed distance field of the mesh (negative inside) on a `dim`³
grid (default 64) framed to the mesh after its `fit:`. The mesh resolves as a file source does.
`algorithm` is `v2` (the default), `v1` or `igl`. A reader that lacks `igl` warns and uses `v2`;
another value warns and uses `v2`. A reader built without SDF support warns, and the node is left
out.

**Assets.** `source: {asset: <id>}` draws the mesh of the document's `assets:` entry `<id>`. An
asset is read and fitted once, from its own `source:` and `fit:`, the first time a node uses it, and
every node on it shares the mesh. Each node keeps its own transform, material and tags. An `<id>`
the `assets:` block does not have warns, and the node is left out.

**Datasets.** `source: {data: <name>, item: <output>}` names the document's `data:` entry `<name>`
(§8.3), at `<scope>.data.<name>` (a leading `/` names it from the application's root). A node of a
type that does not read the dataset itself (below) is a **data node**:

- At realize it is an empty group, and its dataset is asked to load (a lazy one too).
- Once the dataset's `status` is `ready`, the node draws into the group its `item:`, or else the
  first of the dataset's `world`, `geometry`, `terrain` and `volume` that it holds. A world draws as
  its terrain and its items; a mesh or a height field as one mesh; a volume as one volume.
- It draws again each time the dataset's `rev` changes or the document's link names another
  dataset. What it drew before goes, and so do its bodies.
- An `item:` the dataset does not hold yet draws nothing, without a warning, until a program puts
  it there. A dataset that holds nothing it can draw warns.
- Its terrain is its height field (`ground:`, §9.6) and wears the dataset's `satellite` image,
  north up, unless the node has a live texture (§9.4). `tint: satellite` colours the vertices of
  what it drew other than its terrain by that image.
- Its `material:` applies to what it drew when the node gives one; otherwise a world keeps its
  surfaces' colours. Its `casts_shadow:` applies to what it drew too. Its terrain is drawn opaque.
- `frame: true` (or `first`) frames the main view's camera on what it drew the first time it
  draws; `frame: always` does so each time; `false` (or `none`) leaves the camera alone. Another
  value warns. `frame:` on a node with no dataset warns.
- A world dataset takes the world look keys a `generated_world` takes: `look` (`soft`, the default,
  or `classic`), `water` (a flag; on by default), `underside` (a flag; off by default), `texture`
  (texels, 256 to 4096; 2048 by default) and `sway` (default 1).
- `body:`, `region:` and `water_level:` give it bodies in the physics world (§9.11).

`volren` nodes and the custom types registered to read data (`volume_slice`, `volume_grid`,
`volume_render`, `ribbon`, `draped_link`) are not data nodes: each reads `source: {data}` itself
(§9.5, §9.6). A `source: {data}` with no name warns.

**Sources custom types read.** `{state: <key>}` (the data on a state key), `{stream: <token>}` (a
stream's frames, with `replace:` and `depth:`) and `{node: <id>, key: <key>}` (the data another
node publishes) have no meaning for the built-in `geometry`, `volume`, `volslice` and `group`
types. A reader hands such a source to the node's realizer as written (§9.6). A `{node}` with a
`.` in it is a state path; otherwise it names a node realized before this one, and `key:` the key
under it (each type has its default). A `geometry` node with only such a source has no source, and
warns.

**Guide:** §5.4, §5.17, §5.18.

### 9.4 Materials

A node's `material:` (`$defs/material`) says how its meshes are drawn. A node with no `material:`
keeps its renderer's defaults.

**Phong shading.** `color` is the base colour, `[r, g, b]` in 0..1 (default `[0.8, 0.8, 0.9]`).
`ambient` (default 0.2) and `diffuse` (0.8) are the lighting coefficients. `specular` and
`specular_power` apply only when the material gives one of them (0.25 and 24 when the other is
left out). `single_color: false` draws the mesh's own vertex colours in place of `color`.

**`pbr:`** shades the node physically in place of the Phong keys: `pbr: true` takes the defaults,
or a map gives them.

- `metallic`: 0 (the default) a dielectric, 1 a metal.
- `roughness`: 0 a mirror, 1 matte; 0.5 by default.
- `emissive: [r, g, b]`: a colour the node glows with whatever lights it; none by default.
- `coat`: a clear coat, its strength (0..1), or `{strength, roughness}` (1 and 0 when left out).

Each number is 0..1: a value outside warns and is clamped, and one that is not a number warns and
the default is used. An `emissive` that is not three numbers warns and is not used. The base colour
is the node's `color`, texture or vertex colours, read as sRGB. A light lights a `pbr:` node face on
as brightly as a Phong node with `diffuse: 1`. The Phong keys beside `pbr:` warn and do not apply.

**The environment.** The scene's `environment:` is the light that reaches `pbr:` nodes from all
round: a gradient about +z from `sky` (straight up) through `horizon` to `ground` (straight down),
each `[r, g, b]` in 0..1. It lights every side of a `pbr:` node and is what a metal reflects;
Phong nodes ignore it. A colour that is not three numbers warns and is not used, and a channel
outside 0..1 warns and is clamped. A scene with a `pbr:` node and no `environment:` (or
`environment: true`) gets the default: sky `[0.50, 0.53, 0.60]`, horizon `[0.42, 0.42, 0.42]`,
ground `[0.20, 0.19, 0.18]`. `environment: false` (or `none`) lights `pbr:` nodes with the lights
alone. Any other value warns and is ignored. The main view and every viewport are lit by it.

**Textures.** `texture: <uri>` (or `{uri}`, `{file}`) drapes an image over the node's mesh through
its UVs, UV (0, 0) at the image's bottom-left corner. The URI resolves as a node's source does
(§9.3). A mesh with no UVs shows one texel. An image that cannot be resolved or read warns, and the
node is drawn without it.

**Live textures.** `texture: {stream: <name>}` is fed by a stream while the scene runs. The name is
a stream token, or a state path holding a raster mirror; the reader looks for it as written and
resolved by the bind rule (§7.1), each frame until it is live, so the producer may start before or
after the scene. A raster stream's frames each carry the rectangles that changed, and a reader
SHOULD upload only those. Any node that draws a mesh wears it: a `geometry` node, a custom type
whose realizer returns a mesh, and a data node's terrain (UVs over the terrain's extent). A group
warns, and so does a mesh with no UVs. A texture with a `stream:` and a file warns, and the stream
is drawn.

**`uv:`** orients the image in texture space, in this order: `flip_u` and `flip_v` mirror it;
`rotate` turns it 0, 90, 180 or 270 degrees counter-clockwise on the surface; then
`uv * scale + offset` (each a number or `[u, v]`). A `rotate` that is not a multiple of 90 warns
and is not applied. A data node's draped image takes it too.

**`opacity:`** is how opaque the node's meshes are drawn: 1 solid (the default), 0 invisible. It is
one of:

- a number: a value outside 0..1 warns and is clamped;
- a state key, or `{bind, default}`: the node follows the key each frame, as a bound `visible:`
  does. The key is read without being seeded, and clamped to 0..1. `default` (1 when left out)
  holds while the key is unset or not a number.

Anything else warns. A see-through mesh is drawn in the translucent pass, even with `opaque:
true`, and casts no shadow. The opacity reaches every mesh the node draws: its own, a data node's
(each redraw included), and a custom type's. A volume node ignores it.

**`opaque: true`** draws the node opaque whatever its texture or colours hold, so the reader need
not scan the texture for alpha.

**`shader:`** changes how a node's mesh is shaded: a preset's name, or a map with `preset:`,
`disable_coord_shift:` and `vertex:` and `fragment:` lists of `{at, code}` GLSL splices, each
replacing the renderer's marker `at` with `code`. The preset applies first, then the splices in
order. A preset is a named effect the host registers; libcvc registers `terrain_bump` and `bark`.
An unknown preset warns. It applies to a node that draws a mesh, a custom type's included; other
nodes ignore it. A reader whose renderer does not run GLSL MAY ignore it.

**Guide:** §5.4.

### 9.5 The built-in node types

#### `type: geometry`

**Schema:** `$defs/node_builtin`.

A mesh: a file, an asset, a primitive or a heightfield (§9.3), drawn with its material (§9.4). It
is the default type. `model:` draws a model in place of the node's own geometry, fitted into the
box that geometry spans: `{data: <name>, file: <file>}` (a file in the package of the document's
`data:` entry), a file, or the name of an installed model. While the model loads the node draws its
own geometry, and it keeps it when the model cannot be had, with a warning. A body on the node
keeps the node's own shape (§9.11). **Guide:** §5.4.

#### `type: volume`

**Schema:** `$defs/node_builtin`.

A volume read from `source: {file}`, drawn by the renderer's GPU volume mapper. A `volume` node
with no file warns and is left out. `volume: {shaded, transfer_function}` gives its shading and
its colours and opacities. The material's `ambient`, `diffuse` and `specular` are its lighting
coefficients; `color` does nothing. A legacy transfer function's point values are data values;
with none, the node draws a grey ramp over its data range. A volume casts nothing into the scene's
shadow maps. **Guide:** §5.4.

#### `type: volren`

**Schema:** `$defs/node_builtin`.

A volume drawn by libcvc's raycaster: read from `source: {file}`, computed from `{sdf}`, or, with
`{data}`, `{state}` or `{node, key}`, the volume the app holds there, followed as it changes. A
followed volume's key is kept at `<node>.source.volume`, where a program may point it elsewhere,
and `fit:` beside it warns and is ignored. A `volren` node with none of these sources warns and is
left out. `volren:` sets the raycast:

- `shaded` (default `true`) and `unshaded` (default `false`) turn its two passes on;
  `distance_field`, `steps` (512), `ambient` (0) and `resolution_scale` (0.5) tune it; `backend`
  is `cpu` (the default), `cuda` or `automatic`.
- The raycast is marched a few pixels at a time: on the node's worker thread, or, where there are
  no threads (single-threaded wasm), for about `<node>.volren.slice_ms` (10) of each frame, so it
  never holds a frame up. A slow one shows a coarse preview first and fills in over it
  (`<node>.volren.preview`: 0 picks the factor, 1 never previews). Its progress is the job keys
  under `<node>.raycast` (`busy`, `progress`, `phase`, `status`), for a `progress:` widget.
- `lights:` are the raycaster's own lights, each a `color` and a `direction` toward the light,
  apart from the scene's `lights:`.
- `isosurfaces:` are surfaces at data values, each with `opacity` (1), `color` (`[1, 1, 1]`) and
  `shininess` (10).
- `shadows: true` (or `{enabled, strength}`) casts the node's lights through the volume onto
  itself. A volume casts nothing into the scene's shadow maps.

A node with no isosurface and an empty transfer function, or with both passes off, warns that it
draws nothing. A shaded node with no lights and `ambient: 0` warns. **Guide:** §5.4, §5.17.

#### `type: volslice`

**Schema:** `$defs/node_builtin`.

A volume drawn as planes facing the camera, blended back to front, unlit: read from
`source: {file}` or computed from `{sdf}`. A `volslice` node with neither warns and is left out.
`volslice:` sets `quality` (0.5), `max_planes` (1000), `near_plane` (0), `filter` (`linear` or
`nearest`), `opacity_correction` and the transfer function. An empty transfer function warns that
the node draws nothing. A volume casts nothing into the scene's shadow maps. **Guide:** §5.4.

#### `type: group`

**Schema:** `$defs/node_builtin`.

A node that draws nothing of its own: its transform, visibility, tags and clip hold for its
children. **Guide:** §5.4.

**Transfer functions.** The three volume types, and the custom volume types, colour a volume
through a transfer function (`$defs/transfer_function`). It has two forms.

- **The model form** is any map with `domain`, `opacity_cubed`, `resolution`, `preset`, `vinay`,
  `color`, `alpha`, `isocontours` or `dims`. `preset` (an unknown one warns, and the default is
  used) gives the starting point, then the `vinay` file's nodes (a URI resolved against the
  document's directory; one that cannot be read warns), then each of `color`, `alpha` and
  `isocontours` given replaces that list. Node positions are 0..1: a colour or alpha node outside
  warns and is dropped, an isocontour outside warns and is clamped, and a malformed node warns and
  is skipped. A `color` or `alpha` list left with no node warns and keeps the starting one.
  `domain` is `auto` or `[min, max]` (or `{min, max}`) with max past min; anything else warns and is
  `auto`. Without `domain`, a legacy `window:` gives it. `resolution` is 2 to 65536, and `dims`
  only 1; anything else warns.
- **The legacy form** is `points:` (`{value, color: [r, g, b, a]}` in data units), with `window:`
  and `auto_domain:`. Legacy points beside model keys warn and are ignored.

A key of neither form warns. The node keeps its transfer function, as a model, at
`<node>.transfer_function`, where a `tf_editor` edits it live.

Two keys sit beside either form and say what the node does with its model:

- **`fit_opacity: true`** fits the opacity to each volume's histogram while the model holds the
  seed or an earlier fit: the commonest bin at either end of the axis, and the run of bins beside
  it, is clear; past it a linear ramp to 1, cubed. An edit ends the fit. A value other than a flag
  warns and is ignored.
- **`follow: <id>`** (`volume_render` and `volume_grid`) draws through the model of the node `<id>`
  beside this one, at `<id>.transfer_function`, instead of one of its own: this node seeds, ranges
  and publishes nothing, and an edit to that model redraws both. An id that names no node beside
  this one warns and is ignored, and so does `follow:` on a `volume_slice` (it shares a plane's
  model through `volume_of:`).

**Guide:** §5.4, §5.18.

### 9.6 Custom node types

A `type:` that is not a built-in names a custom type: a realizer a host registers on its app
(libcvc: `register_scene_node_type`). A reader realizes a node of a custom type with that realizer.

- **Props.** Every key the built-in parser does not read (anything but `node`, `id`, `type`,
  `source`, `material`, `transform`, `fit`, `visible`, `volren`, `volslice`, `volume`, `shader`,
  `clip`, `body`, `children`, `casts_shadow`, `tags`, `repeat`, `on_pick`, `use` and `args`) is
  handed to the realizer as written, as the node's props. So is a `source:` the built-ins have no
  meaning for (§9.3). A type's schema entry lists its props.
- **The shared keys.** `transform:`, `visible:`, `tags:`, `casts_shadow:`, `clip:`, `label:` and
  `on_pick:` apply to a custom node as to any node. `shader:`, `material: {opacity, opaque}` and a
  live texture apply when its realizer returns a mesh. The rest of `material:` is the realizer's
  to apply.
- **Seeded keys.** Most realizers seed state keys from their props, so a prop is the starting value
  that a bound panel then edits live. A type whose keys are scene-wide puts them under its `keys:`
  prop when it has one, in place of their first segment, so a scene can hold two of the type, each
  with its own panel.
- **Datasets.** A type registered to read data takes `source: {data}` itself. Any other custom
  node with `source: {data}` is a data node (§9.3), and its realizer is not called.
- **Children** of a custom node are realized under the node its realizer returns.

**A type the reader lacks.** A host that draws scenes MUST check the `node:` entries of `customs:`
(§8.1) before it realizes the document's scenes. For a required type it lacks, it warns, naming
each, and realizes none of the document's scenes; it MAY refuse the document instead. For an
optional type it lacks, it warns. A node of a type the reader lacks, declared or not, warns and is
left out with its subtree (§9.1).

libcvc's cvcGL bundles the types below (`register_cvcgl_extensions`), except `stream`, which a host
that runs documents registers (`AriRuntime`). `mesh_lab` and `fe_lab` are in a libcvc built with
libigl only. In the entries, `<node>` is the node's state path (§9.1).

#### `type: boat`

**Schema:** `$defs/n_boat`.

A boat in the scene's physics world, afloat on a `water` node's sea (`water:`, the scene's first by
default): a hull, a propeller and a rudder or an outboard, from `preset:` (`launch`, `jonboat` or
`tactical`). It starts at its transform's x, y and heading. `drive: keys` steers it by its
`throttle` and `rudder` keys; `drive: nav` sends it to its `goal`. Its keys and its telemetry are
under its id in the document's scope, or under `keys:`. It is drawn as its hull, or as its
`model:`. It runs without a renderer too. **Guide:** §5.4.

#### `type: cloud_sky`

**Schema:** `$defs/n_cloud_sky`.

A deck of drifting, slowly changing L-system cumulus over its `ground:` node's extent: the nearest
clouds as volumes, the rest as distance slices. It shades the ground and its `receivers:`. It seeds
the `sky.*` keys. With a scene wind (§9.11) it drifts with the wind. It is drawn in metres on its
node's plane: `metres_per_unit:` is the metres in one of the node's units, and `anchor:` (`none`,
`camera`, or `tangent` with `radii:`, which lays the deck's shells on that ellipsoid) keeps its
patch under the camera, its sun then the scene's light. Its group carries its id; its volumes and slices are under it. **Guide:** §5.4.

#### `type: contour_lab`

**Schema:** `$defs/n_contour_lab`.

A stack of planar contours on parallel slices, from a file, another node (`{node, key}`) or a
state key, drawn as polylines, and the surfaces the contour tiler builds through them, one per
component. It seeds `<node>.tiler.*`, where `request` loads, tiles and stops. **Guide:** §5.4.

#### `type: draped_link`

**Schema:** `$defs/n_draped_link`.

A strip between two points on a ground that follows the terrain: its ends two nodes (`between:`,
followed each frame), two points (`from:`, `to:`) or a `source:`. Its colour is fixed, or a value
through a ramp. It reads `source: {data}` itself. **Guide:** §5.4.

#### `type: entity_layer`

**Schema:** `$defs/n_entity_layer`.

A layer of the world's vehicles (§9.11) drawn at scale: those its `of:` takes, as one mesh per
archetype and level of detail, and the followed and the nearest (`promote:`) as their own nodes.
A layer of at most `threshold:` vehicles draws each as its own node. A scene with none has one over
every vehicle. **Guide:** §5.4.

#### `type: fe_lab`

**Schema:** `$defs/n_fe_lab`.

A volume (`source: {file}` or `{sdf}`) meshed into tetrahedra or hexahedra, with a Poisson, heat or
eigenmode problem solved on the tetrahedra, drawn on the boundary and on a cut. It seeds
`<node>.fe.*`. libigl builds only. **Guide:** §5.4.

#### `type: forest_trees`

**Schema:** `$defs/n_forest_trees`.

A forest of L-system pines and branching trees scattered on the dry land of its `ground:` node,
the pines swaying in the wind. It honours `shader: {preset: bark}`. It seeds the `forest.*` keys.
**Guide:** §5.4.

#### `type: generated_world`

**Schema:** `$defs/n_generated_world`.

A world made by libcvc's world generator: terrain, roads, buildings, trees, rocks and water. The
node itself is the terrain, and its height field is the ground for `ground:`. The rest is drawn by
top-level nodes beside it (`<id>_props`, `<id>_buildings`, `<id>_roads`, `<id>_foliage`,
`<id>_needles`, `<id>_water`) that follow its visibility. It seeds the `world.*` keys. Each world
it makes is its dataset `<scope>.data.<id>` (or its `data:` prop), and `body:` makes that world's
colliders (§9.11). It runs without a renderer too. **Guide:** §5.4, §5.17.

#### `type: mesh_lab`

**Schema:** `$defs/n_mesh_lab`.

A triangle mesh read as a `geometry` node's is, which it smooths, decimates, repairs and orients on
request, colours by curvature, geodesic distance or an eigenfunction, and skeletonizes. It seeds
`<node>.mesh_ops.*`. Its surface is tagged `surface` and its skeleton's children `skeleton`, so a
view can show either. libigl builds only. **Guide:** §5.4.

#### `type: molecule`

**Schema:** `$defs/n_molecule`.

A molecule the app holds, drawn as ball-and-stick, spacefill, sticks or a cartoon. `source:` names
it: `{data}` a dataset the `molecule` decoder read, `{state}` or `{node}`. A `source: {file}` warns,
since the node reads no file. Its props seed `<node>.*`, a key per view parameter and `spheres`,
and it keeps `<node>.chains.<i>.visible` per chain. A parameter out of range or not one of its
choices is an error in `<node>.status`, and what was drawn stays until it is fixed. It publishes
the molecule at `<node>.molecule`. A pick on it reports the atom it meets, or on its sticks or
cartoon the nearest atom. **Guide:** §5.4.

#### `type: nav_swarm`

**Schema:** `$defs/n_nav_swarm`.

A swarm of navigating vehicles crossing the city of its `city:` dataset; or, without one or when
it does not load, its `arena:` (an open field it draws up), or else a synthetic city. It steps on
the scene clock. It seeds its keys under `keys:` (default `swarm`) and publishes `stats.*` there.
Its `swarm_layer` children draw it. **Guide:** §5.4.

#### `type: ribbon`

**Schema:** `$defs/n_ribbon`.

A line strip whose points come from `source:` (a state key, a dataset's output or a stream) or
from `points:`, drawn again each frame its source changed, writing only the points that changed.
It may be draped on a `ground:` and coloured by a value through a ramp. It reads
`source: {data}` itself. **Guide:** §5.4.

#### `type: stream`

**Schema:** `$defs/n_stream`.

A quad in the XY plane, `width` by `height` (1 each by default), textured with an open stream's
frames (`stream:` or `token:`): a raster a rectangle at a time, other streams a frame at a time.
It never opens a stream. A node with no token warns and is left out; a token that names no live
stream warns, and the quad is drawn without a texture. **Guide:** §5.4.

#### `type: swarm_layer`

**Schema:** `$defs/n_swarm_layer`.

One drawn part of the `nav_swarm` node it sits under, by `layer:`: `agents`, `flags`, `goals`,
`trails`, `path`, `belief`, `dots`, `targets`, `city`, `ghosts`, `plan`, `route`, `sensor` or
`follow` (an empty node at the followed vehicle, for a track camera). A layer not under a
`nav_swarm`, or of another name, warns and is left out. **Guide:** §5.4.

#### `type: vehicle_preview`

**Schema:** `$defs/n_vehicle_preview`.

The vehicle archetype `<vehicles>.selected` names (`vehicles:`, default `vehicles`), in the spawn
keys' colours, standing at the node's position and turning `spin` degrees a second (20).
**Guide:** §5.4.

#### `type: volume_grid`

**Schema:** `$defs/n_volume_grid`.

Three axis-aligned planes of a volume the app holds (`source: {data}`, `{state}` or
`{node, key}`; it reads no file), with point classes, contours and a segmentation drawn on them.
Each prop seeds a `<node>.grid.*` key while that key is empty. It publishes the volume it shows at
`<node>.grid.volume`. `<node>.grid.request` takes one command, and empties when it runs. It waits
first for the volume and then, unless it is `stop`, for the points and the session the node names:
until data come in at their keys, or the dataset they come from is done loading without them.
`<node>.grid.status` says what it waits for. **Guide:** §5.4, §5.17.

#### `type: volume_render`

**Schema:** `$defs/n_volume_render`.

One volume the app holds (`source: {data}`, `{state}` or `{node, key}`; it reads no file), drawn by
the renderer `<node>.renderer` names (`vtk`, the default, `volren`, `volslice` or `none`), which a
program may switch while the document runs, through one transfer function. **Guide:** §5.4.

#### `type: volume_slice`

**Schema:** `$defs/n_volume_slice`.

One axis-aligned plane of a volume, a quad coloured through the node's transfer function, its
children drawn on top as overlays. The volume is a file, an SDF, a volume the app holds, or
another `volume_slice` node's (`volume_of:`). It seeds `<node>.slice.*`. **Guide:** §5.4.

#### `type: water`

**Schema:** `$defs/n_water`.

The sea over everything below `level` on a ground: wave cascades for the wind, a swell following
the coast, foam, and the swash on the beach. Its ground is its `ground:` node (a `generated_world`
or a heightfield); a `ground:` that names none warns and draws nothing, and without `ground:` it
is the open sea, `depth` metres deep. Its `world:`, as on any node, makes it one of that scene
world's nodes (§9.11), and does not name its ground. It seeds the `water.*` keys. It is drawn in
metres on its node's plane: `metres_per_unit:` is the metres in one of the node's units, and the
open sea's `anchor:` (`none`, `camera`, or `tangent` with `radii:`, which lays the sea on that
ellipsoid) keeps its patch under the camera. With `body:` (on a ground, in the world's metres) it is also one fluid field in the
physics world, the same sea, so bodies float on the waves drawn. It runs without a renderer too.
**Guide:** §5.4.

#### `type: wave_sea`

**Schema:** `$defs/n_wave_sea`.

A water-depth volume of travelling waves over its `ground:` node's terrain, filled again each frame
so that the sea rolls. It seeds the `sea.*` keys. **Guide:** §5.4.

#### `type: weather`

**Schema:** `$defs/n_weather`.

The scene's weather: storm cells on a schedule hashed from its props and the world clock, and the
storms its `events` start, so every client with the same keys sees the same storms. It drives the
`cloud_sky` whose key root `sky:` names (default `sky`), draws rain and lightning, sets the
physics materials' wet friction, and adds the storms' gust fronts to the scene wind. It seeds the
`weather.*` keys. **Guide:** §5.4.

### 9.7 Lights, cameras and views

#### `lights:`

**Schema:** `$defs/light`. **When:** start step 8, after the nodes.

Each entry is one light, or a rig of several.

- **A light** has a `kind`: `directional` (the default), `spot` or `fill`; any other is
  `directional`. A directional light's direction is its `azimuth` (degrees) and `elevation`
  (degrees above the horizon; 45 by default); `pos` and `target` do not apply. Seen from above,
  the light sits toward (sin a, -cos a): azimuth 0 puts it toward -y, shining toward +y, and 90
  toward +x, so it grows counter-clockwise. A camera's `azimuth` and a vehicle's heading count
  from +x instead. A spot or fill
  light shines from `pos` toward `target` in a cone of `cone` degrees (45). `intensity` (1) and
  `color` (`[1, 1, 1]`) apply to each.
- **A rig** (`rig:` `three_point`, `overhead`, `dramatic` or `flat`; any other is `three_point`) is
  a whole lighting setup. It is aimed at `stage: {center, radius}`, or else framed on what the
  nodes drew. Its tuning keys (`sun`, `key`, `fill`, `back`, `warmth`, `environment`, `ambient`,
  `wash`) each change one part of the preset, and a key left out keeps the preset's. `sun: true`
  makes the key light a directional sun over the whole scene. The key's `azimuth` places it
  around the stage as a directional light's places it. `wash: 0` removes the overhead ring.

A light that cannot be created warns. **Guide:** §5.4.

#### `cameras:`

**Schema:** `$defs/camera`. **When:** start step 8; framed the first time a view shows it.

Named cameras that viewports draw from with `camera: <id>`. Each is at
`<scope>.viewers.<id>.camera`, so every view on it moves when any of them does. An entry with no
id is skipped. A named camera is framed on the whole scene the first time a view shows it.

- `mode` is `orbit` (the default), `fly`, `track` (following the node `track:` names, or the
  vehicle `entity:<name>` names, §8.6 `relay:`), `map` (top down) or `slice` (down one axis).
- `azimuth` and `elevation` (degrees) are where an orbit starts, and `zoom` a factor on the framed
  distance (2 is twice as close).
- **Authored viewpoints.** `position` and `target` (world coordinates) are the eye and what it
  looks at; together they replace `azimuth`, `elevation` and `zoom`. A `target` alone turns the
  framed view to look at it from the same angle and distance; a `position` alone looks from there
  at what the view framed. In `fly` mode the eye stands at `position` facing `target`. `up` is the
  world's up axis the camera turns about (+z by default; not all zero). `fov` is the vertical field
  of view in degrees, more than 0 and less than 180; otherwise the camera's own (30). `near` and
  `far` fix the clipping distances when 0 < `near` < `far`; otherwise they are fitted to what the
  view draws. `orthographic: true` is a parallel projection in `orbit`, `fly` and `track`, and
  `height` its height at the target at the start. `map` and `slice` take `near` and `far` and frame
  themselves otherwise.

An entry named `main` is where the main view's camera starts. It is not a named camera:
`camera: main` on a viewport follows the main view. A document SHOULD NOT give a named camera and
a viewport's view one name. **Guide:** §5.18.

#### `main_view:`

**Schema:** `$defs/scene/properties/main_view`. **When:** each frame.

The tags the main view shows and hides, as a viewport's `show:` and `hide:` do (§9.1). The main
camera is framed on the nodes it shows. **Guide:** §5.18.

#### `shadows:`

**Schema:** `$defs/scene/properties/shadows`. **When:** start step 8; the focus each frame.

Shadow maps the lights cast. `enabled` (a flag; off by default) turns them on; a request the
renderer cannot meet warns. With them on, `resolution` (1024) is each map's size in texels,
`update_interval` (1) the frames between bakes, and `softness` (2) the edge filter's radius in
texels. Between bakes the maps hold each caster where it stood at the last one. `focus:` spends the
maps on a sphere and leaves the scene past it unshadowed:

- `{center, radius}`: a fixed sphere (with a radius above 0).
- `camera`, or `{follow: camera, min_radius, max_radius, per_distance, lead, lift, ground}`: each
  frame a sphere of radius `min_radius + per_distance × (the eye's distance to its focal point)`,
  held to `min_radius` .. `max_radius` (150 .. 600; `per_distance` 3), centred `lead` radii (0.5)
  ahead of the focal point along the view's heading and `lift` (20) above the `ground` node's
  height there, or the focal point's.

Volumes and see-through meshes cast nothing into the maps, and a `casts_shadow: false` node
nothing. **Guide:** §5.4, §5.18.

#### `chrome:`

**Schema:** `$defs/flag`. **When:** start step 8.

Whether the scene draws the renderer's diagnostic grid, axes and bounding box. Left out, the main
scene keeps the host's setting. **Guide:** §5.4.

#### `background:`

**Schema:** `$defs/scene/properties/background`. **When:** start step 8.

What the view clears to: `[r, g, b]`, or `{top, bottom}`, a vertical gradient. Left out, the main
view keeps the host's background. **Guide:** §5.4.

#### `label:` and `entity_labels:`

**Schema:** `$defs/node_builtin/properties/label`, `$defs/scene/properties/entity_labels`.
**When:** each frame.

A node's `label:` is text drawn over it in screen space: a string, or a map of `text` (or `bind`, a
state key read as it draws), its anchor and offset, its colours, backdrop and edge, its size,
`scale` and `focus`, and `fade: [near, far]` by the distance from the camera drawing it. A label
with no text shows the node's id. A label is drawn only where its node is, farthest first. A
malformed key warns. `entity_labels:` (`true` for the default look, or a map of the same keys,
`text` `"{name}"` by default with `{name}`, `{id}`, `{archetype}` and `{team}` filled in) gives each
world vehicle (§9.11) a label. **Guide:** §5.21.

### 9.8 Picking

#### `on_pick:`

**Schema:** `$defs/program`. **When:** on each press, drag and release in an `input: pick` viewport.

A node's `on_pick:` is an action (§7.5), a program or a bare name for a host handler. It runs when a
press in a viewport with `input: pick` lands on the node, or on a descendant with no `on_pick:` of
its own: a group's handler covers its children, and a child's own replaces it. A press that hits no
such node runs none.

- The node the press lands on keeps the press: its `on_pick:` runs again on each drag and on the
  release, wherever they land.
- `event` holds the pick's fields, as the viewport writes them under its `pick:` key: `x`, `y`,
  `z` (the world point, empty for a miss), `hit` (`1` or `0`), `node` (the node under the pointer
  now), `tags`, `button`, `mods`, `phase` (`down`, `drag` or `up`), `view` and `seq`, and on a
  `volume_slice` node `i`, `j`, `k`, `value` and `axis`.
- It runs in the document's scope, wherever the viewport sits.
- The viewport's own `on_pick:` runs too, in the viewport's scope. The two are separate actions,
  and a document MUST NOT depend on which runs first.

**Guide:** §5.4, §5.18.

### 9.9 Prototypes and repeated nodes

#### `use:` and `args:`

**Schema:** `$defs/node_builtin/properties/use`. **When:** load step 9.

A node with `use: <name>` stands for the `prototypes:` entry `<name>` (§8.5). The reader expands it
while it parses the scene:

1. The prototype is copied, without its `args:`.
2. Each `{name}` token in its values is replaced by the using node's `args:`, else the prototype's
   own `args:`, as an `include:`'s are (§4.4): in values only, in one pass. A token neither names
   stays as written, so a `{i}` reaches `repeat:`.
3. The using node's keys go over the copy. Each key it gives replaces the prototype's, except
   `material:`, which merges key by key, and `children:`, which come after the prototype's. Its own
   values are not substituted.
4. The instance's id is the using node's, else the prototype's own, else `<name>`.

The expansion is parsed as a node. Each instance is its own node, with its own state subtree,
transform, material and tags. A prototype's nodes may `use:` other prototypes. A name no prototype
has, or a prototype within itself at any depth, warns and is not expanded: the node is read with
its other keys. Each `use:` is a level toward the scene's nesting limit (§4.5). The schema checks
each expansion as a node, once for each set of args.

A part of a prototype that draws a file, a URI or a primitive is read once for all its instances
and shared, as an asset's mesh is, unless its `source:` or `fit:` holds a `{name}` token, or it has
a `body:` or a `world:`, or (for the prototype's root) the using node gives a `source:` or `fit:`
of its own. **Guide:** §5.18.

#### `repeat:`

**Schema:** `$defs/repeat`. **When:** load step 9; counted at realize and each frame.

A node with `repeat:` is a template, drawn as that many copies beside one another, as a widget's
`repeat:` draws its instances.

- **The count** is a whole number (a negative one is 0), a state key (resolved by the bind rule;
  its value an integer, or a number cut to one; anything else 0), or a read-lane expression,
  starting with `(` (§7.5). The most is 4096: a larger count warns and is held to 4096. A reader
  with no read lane draws no copies of an expression's node, and warns once. A `repeat:` that is
  not a scalar warns and is ignored.
- **Each copy** is the template with `{i}`, its 0-based index, filled in: in its id, its `visible:`
  and `opacity:` keys, its tags, its source's file, asset, dataset and item, its texture and stream,
  its clip offsets' keys, its `on_pick:`, every string in its props, and the same in its children.
  An id without `{i}` gets `_{i}`. A child with a `repeat:` of its own numbers its own copies: a
  nested `repeat:` warns, and `{i}` there is its own index.
- **The count is live.** Each frame the reader counts again and adds or removes copies to match,
  the last copies going first. A copy that goes takes with it everything it brought.
- **Placing copies.** A copy added while the scene runs starts at the pose its keys already hold
  (§9.2), so a program may write a new copy's count and its position in one step; otherwise at the
  template's `transform:`.
- **Not on copies.** `body:` and `world:` on a repeated node or below it warn and are dropped, since
  the physics world and the worlds are built once.

**Guide:** §5.4.

### 9.10 Animation and the scene clock

#### `animations:`

**Schema:** `$defs/animation`. **When:** start step 8; each frame.

Each entry moves nodes or writes state keys along keyframes over the scene clock. A scene with an
animation runs on the scene clock, as `clock: {}` would make it.

- **Its id** (`animation:` or `id:`) is a key segment: one that is empty or holds a `.`, `/` or space
  warns, and the entry is ignored.
- **Its length** is `duration:` when it is above 0, or else the later of its latest keyframe's
  time and its longest clip's length. A `duration:` that is not a number of 0 or more warns and is
  0.
- **At its end** it stops (`loop: false`, the default), starts over (`true`) or turns back
  (`pingpong`). Any other value warns and stops.
- **`speed:`** (1) is seconds of animation a second of the clock; below 0 it plays backwards. A
  `speed:` that is not a number warns and is 1. `autoplay: false` waits until it is played.
- **Its keys**, in the document's scope: `animations.<id>.time` (seconds into it), `.playing` (`1`
  or `0`) and `.speed`. At realize the reader writes `.speed` from the document. Each frame it reads
  them, then writes `.time` and `.playing`. A `.time` a program wrote is a seek, held to the
  length; a `.playing` it wrote plays (`1`, `true`, `yes` or `on`) or pauses. An animation that
  stopped at its end and is played again starts over.
- **Tracks.** Each moves one thing along `keys:`, a list of `[seconds, value]`, sorted by time.
  Before its first key a track holds the first value, and after its last the last.
  - `node: <id>` with `key:` `position`, `rotation` (degrees, §9.2), `scale` or `color` (each three
    numbers), `opacity` (0..1) or `visible` (shown above 0.5). The id names every node with it, at
    any depth, so it moves each repeated copy's and each prototype instance's. A path `a/b` names
    the `b` under each `a`. `color` and `opacity` act on a node that draws a mesh.
  - `state: <key>`, resolved by the bind rule: the value, one number or numbers joined by commas,
    is written there.
  - `interpolation:` is `linear` (the default), `step` (each key's value until the next) or
    `smooth` (a cubic through every key, its slope 0 at the first and last). Each number
    interpolates on its own, so `[0, 0, 0]` to `[0, 0, 360]` in `rotation` is a whole turn.
  - A track that names neither or both of `node:` and `state:` warns and is left out. So does a
    node track whose `key:` is not one of those above, and a track whose `keys:` are not
    `[seconds, value]` pairs, the seconds 0 or more and the values of one width (three numbers
    for `position`, `rotation`, `scale` and `color`; one for `opacity` and `visible`). An
    `interpolation:` not listed warns and is `linear`.
  - A track that names a node no node declares warns at realize. An animation with no track left
    warns.
- **Clips.** `{node: <id>, clip: <name or number>}` plays a clip of the model the node draws from a
  glTF, FBX or Collada file: at the animation's time t the node draws the model posed t seconds
  into the clip (its nodes' keys, its skins and its morph targets), with the node's `fit:` kept. A
  clip track's `key:`, `keys:` and `state:` warn and are not used. A clip the model does not have,
  or a node with no model file, warns at realize, naming the clips the model has. A node whose mesh
  is not its file's (a level-of-detail ladder, §9.12, or a `model:` in its place) is left as it is.
- **One writer a key.** A body moves its node every step, and a bound `visible:` writes its node's
  visibility every frame. A document SHOULD NOT animate the pose of a node with a moving body, or the
  visibility of a node with a bound `visible:`; the result is not specified.

**Guide:** §5.4.

#### `clock:`

**Schema:** `$defs/scene/properties/clock`. **When:** start step 8; driven each frame.

The scene's simulation clock: the time physics, animations and the custom types read. A scene with
`clock:`, an animation or a physics world drives the app's world clock each frame; a scene with none
of them leaves it alone.

- `speed_key` (default `sim.speed`) is read each frame as world seconds a wall second (0 pauses),
  and `paused_key` (default `sim.paused`) as a flag. `scale` (1) and `paused` (`false`) seed them
  while they are unset.
- `time_key` (default `sim.time`) is written each frame with the world seconds, and `tick_key`
  (none by default) with the tick count.
- Each key resolves by the bind rule, so the clock and a widget bound to `sim.speed` share one key.
  A key given as `""` turns that lane off.
- The clock's other keys (`mode`, `step`, `fixed_dt`, `realized_speed`, `dropped`) are under the
  prefix the first of those keys has (`sim` by default). Each increment of `step` runs one quantum
  more, paused or not.
- `hz` is the world's rate, a whole number of ticks a second from 10 to 240 (120 by default); any
  other value warns. `max_lag` is how far, in seconds of world time, the world may fall behind its
  clock before the clock lets the time go, more than 0 and at most 10; any other value warns.

**Guide:** §5.4.

### 9.11 Physics and worlds

#### `physics:`

**Schema:** `$defs/scene/properties/physics`. **When:** start step 8, once every node exists;
stepped each frame.

The scene's rigid-body world. `physics: {}` or a true flag (§2.2) takes the defaults, and a false
flag declares none. A scene has a physics world when it has `physics:` (not a false flag), a scene
`world:`, or a node with `body:` or `world:`; a data node's `body:` alone needs `physics:`. The
world runs on the scene clock, as `clock: {}` would make it.

- `gravity` is `[x, y, z]` in m/s² (default `[0, 0, -9.80665]`).
- `fixed_dt` is the seconds a step takes: a whole number of the clock's quanta (1/120 s by
  default), 0 for one quantum. Another value is rounded to a whole number of quanta, with a warning.
- `backend` is `auto` (the default: Jolt where the reader has it), `jolt`, or `null` (also `none`,
  or YAML's null): bodies placed and never moved. A reader without Jolt warns and uses the null
  backend. Another value warns.
- `materials:` are named contact materials, each a `friction` (1) and a `restitution` (0). A
  material that cannot be made warns.

A reader that does not draw scenes MAY still build and step the physics world, from the nodes'
specs alone. libcvc does: the bodies of `geometry`, data, `generated_world` and `water` nodes, and
`boat` nodes, run without a renderer, and another custom type's body warns and is skipped. The
same document reaches the same world state drawn or not. Each step publishes telemetry under
`<scope>.physics.stats`. `physics.enabled` (seeded `1`) turns stepping off and on: while it is off
the world holds still and the steps due are dropped. **Guide:** §5.4.

#### `body:`

**Schema:** `$defs/body`. **When:** start step 8, once every node exists.

A node's rigid body in the scene's physics world: the motion alone (`dynamic`, `kinematic` or
`static`), or a map.

- **Motion.** `dynamic` (the default; `static` for a heightfield), `kinematic` or `static`. A
  static body never moves. Another value warns and is `dynamic`. A kinematic body moves at its
  start `velocity` and `angular_velocity`: forces and contacts never change them, and it pushes
  the dynamic bodies it meets. A kinematic body the world gives poses (a pose entity's chassis,
  the guide's §5.4) reaches each pose at the end of the next step, at the velocity that takes,
  so it pushes what it passes, and holds still there until it is given another. A timed pose is
  reached along a straight line over its span, its angles turning the short way; a pose past the
  jump distance (20 m) is taken at once and pushes nothing.
- **Poses from the document.** A node's kinematic body is given poses by the keys under
  `<physics>.bodies.<node>.pose`, where `<physics>` is the scene's physics key (`physics` in the
  document's scope) and `<node>` the node's id. Only a node whose id is one state-key segment has
  them. They are the node's world pose: `x`, `y` and `z` in metres, all three needed, and
  `heading`, `pitch` and `roll` in radians, 0 when not given, the rotation Rz(heading)
  Ry(pitch) Rx(roll); or `matrix`, 16 numbers row-major, in their place, its scale divided out;
  and `t`, the pose's time in seconds, when it is timed. A value that is not a number counts as
  not given. The world reads them before each step, and a change is a new pose. A timed pose
  after a timed one moves from where the body is over the difference of their times; the first,
  an untimed one, and one whose time is earlier are reached at the end of the next step; one with
  the last one's time is the same pose. A posed body loses its start velocity. After a restart,
  and when its world is switched back on, the body starts where the document put it and takes
  the keys again. A dynamic or static body takes no poses.
- **Shape.** `auto` (the default) collides with what the node draws: a heightfield as terrain, a box
  or sphere primitive as itself, a plane as a thin slab under it, any other mesh as its convex hull
  (dynamic or kinematic) or itself (static). `box` and `sphere` on another mesh fit its bounds;
  `hull`, `mesh` and `terrain` name the rest. A `mesh` body that moves warns and is its hull. A
  `terrain` without a heightfield warns and is skipped. Another value warns and is skipped.
- **Placement.** The body starts at the node's world pose, its scale baked into the shape. A
  skewed or mirrored transform warns, and the body takes its rotation and scale alone. A sphere
  scaled unevenly warns and takes the largest scale. A terrain collides unrotated and unscaled at
  the node's position: a rotation or scale on it warns.
- **Mass.** `mass` in kg; 0 (the default) is `density` (1000 kg/m³) times the shape's volume.
- `material` names a `physics:` material; an unknown one warns and the default is used.
  `velocity` (m/s) and `angular_velocity` (rad/s) are its start. `linear_damping` and
  `angular_damping` apply when given.

A moving body poses its node each step, between the last two steps, wherever the node sits in the
tree; a static body leaves its node as realized. A body on a node that draws no mesh of its own
warns and is skipped, except where a type makes colliders:

- A data node's body is its dataset's world, terrain or geometry, made once the dataset is ready
  and again each time it changes. `region: [min_x, min_y, max_x, max_y]` cuts the world the physics
  sees (a malformed one warns and is ignored), and `water_level:` gives it still water below that
  level.
- A `generated_world` node's body is its world's colliders: its terrain and buildings, static, and
  walls at its edge as its `edge:` says.
- A `water` node's body is its fluid field.

Colliders a type makes are static, and stay where they were made: a transform on the node, a
`shape:`, or a motion other than `static` warns. **Guide:** §5.4.

#### `world:` (on a node and in the scene)

**Schema:** `$defs/node_builtin/properties/world`, `$defs/scene/properties/world`. **When:** start
step 8; switched at the next step after its key changes.

A scene MAY hold several worlds and switch between them. `world: <name>` on a node makes it part of
the world called `<name>`: a generated world, a data node's world, a terrain or a flat ground. One
world is on at a time. The nodes of the others are out of the physics world and are not drawn: a
world node with no `visible:` of its own follows `scene.world.on.<id>`.

- `<scope>.scene.world.source` names the world on. It starts as that key's value when it names a
  world, else the scene `world:` (`world: <name>`, or `{source: <name>}`), else the first node's
  world. A scene `world:` that names no node's world warns. Writing another name switches at the
  next step; a name no world has warns.
- Under `scene.world` the reader publishes `sources` (the worlds' names), `node` and `kind`, `ready`,
  `rev`, `status`, and `on.<id>` (`1` for each node of the world on).
- `cell:` (m) publishes the navigator's grid of the world on under `scene.world.grid`, over a square
  `half:` m either side of the centre (0: all of it).

The vehicles the document's top-level `world:` block offers (§8.6) are spawned into this physics
world and drive on the world that is on. **Guide:** §5.4.

#### `wind:`

**Schema:** `$defs/scene/properties/wind`. **When:** start step 8, before any node reads it.

The scene's one wind. It seeds three keys in the document's scope while they are unset: `wind.speed`
(m/s, the mean wind 10 m up; default 5), `wind.dir` (degrees, the way it blows, from +x toward +y;
default 0) and `wind.gustiness` (0 for steady; default 0.25). A negative speed or gustiness is 0.
`base` (m; 0) is the level the wind's height profile is measured from, read once. While
`wind.speed` holds a number the scene has a wind, and every node that reads one follows it: the
`water` sea, the `cloud_sky` deck, the trees of `forest_trees` and `generated_world`, and the
physics world, where every dynamic body and vehicle feels its drag. Clearing `wind.speed` puts each
node back on its own wind. **Guide:** §5.4.

### 9.12 Levels of detail

#### `lod:`

**Schema:** `$defs/node_builtin/properties/lod`. **When:** load step 9; realized in start step 8;
its rung chosen each frame.

A node's `lod:` makes it a level-of-detail ladder: rungs of the same thing, finest first, one of
them drawn at a time, coarser as the node gets smaller on screen. `lod:` is a flag, which a
`geometry` node takes, or a map with `rungs:`, which a `group` or `geometry` node takes. On another
built-in type, or as a flag on a `group`, it does nothing. A custom type's `lod:` is one of its
props (§9.6), which its realizer reads as its own.

**A mesh's ladder.** `lod: true` on a `geometry` node draws its mesh as a ladder.

- Rung 0 is the mesh itself, drawn at once. The coarser rungs are simplified from it, each with
  its geometric error in the mesh's units, and join the ladder when they are made. libcvc makes at
  most 4, each with about 0.35 of the triangles of the one before and none of fewer than 64, off
  the frame where it has threads. A reader MAY keep a mesh too large to simplify as one rung
  (libcvc: past 2,000,000 triangles, or 60,000 without threads).
- Each rung is drawn as the node's own mesh would be: its material, its texture through the UVs
  the ladder keeps, its `uv:`, its `shader:`, its `opacity:` and `opaque:`, and its
  `casts_shadow:`. The node's `clip:` clips every rung, and its transform, `visible:` and `tags:`
  are the ladder's.
- Only a mesh from a file, a URI or an asset (§9.3) can be a ladder. `lod: true` on a node with a
  primitive or a heightfield, a live texture (§9.4), a `body:`, a `model:` or `children:`, or a
  mesh of fewer than 64 triangles (a quad counts as two), warns, and the node is drawn whole. On a
  data node (§9.3) it does nothing.
- `lod: false` draws the node whole. A scalar that is not a flag (§2.2) is `false`. A `geometry`
  node's `lod:` that is neither a flag nor a ladder of subtrees (below) warns and is ignored.
- Without `lod:`, a reader MAY draw a mesh as a ladder of its own accord. libcvc's `arigl` does
  not; a relay room's view does so for each mesh of 4096 triangles or more that can be one.

**A ladder of subtrees.** `lod: {rungs, bounds}` makes the node a ladder whose rungs are lists of
nodes: a quadtree of tiles, say, where a tile's finer rung is its four quarters, each of which may
be a ladder too.

- `rungs:` is a list of two or more `{error_m, nodes}`, finest first. Another `rungs:` warns, and
  the node is no ladder.
- `error_m` (default 0) is the rung's error, in the node's units. An `error_m` below the rung
  before's, or below 0 for the first, warns and is taken as that rung's (0 for the first).
- `nodes:` are the rung's nodes, read as children are (§9.1): each is a level toward the nesting
  limit (§4.5), and its state subtree is at `<node>.children.<id>`. A rung with no `nodes:` draws
  nothing. A `body:` or `world:` on a rung's node, or anywhere below it, warns and is dropped, as on
  a repeated node (§9.9).
- `bounds:`, `[min_x, min_y, min_z, max_x, max_y, max_z]` in the node's own frame, is the box the
  distance is measured to; without it, the box round what the ladder draws now. A `bounds:` that is
  not a list of six is not used.
- The ladder draws its rungs, not a source of its own: a file, an asset, a primitive or a
  heightfield on it warns and is not drawn, and a `body:` on it warns and it has none. Its
  `children:` are in no rung and are always drawn. Its transform, `visible:`, `tags:` and `clip:`
  hold for every rung.
- The coarsest rung with nodes is made at realize, and drawn until a view chooses another. A finer
  rung's nodes are made the first time it is chosen, as a `repeat:` copy made later is (§9.9), and
  read their files then. A rung that is no longer drawn has its nodes put away, not removed: they
  keep their state and come back as they were.
- A ladder that cannot be seen (hidden by its own or an ancestor's `visible:`, or in a rung that is
  put away) is not chosen for: it keeps its rung, and makes and fetches nothing.
- A finer rung whose nodes read files in `cvcpkg://` packages (§9.3) is made only once those
  packages are in: its nodes' `source:` files and textures, their children's, and those of the
  coarsest rung of a ladder among them. Until then the ladder keeps the rung it draws, and no frame
  waits for a fetch. A rung whose package failed warns once and is passed over: the next coarser
  rung is taken as if it were the one chosen. The rung made at realize reads its files as any node
  does.

**Choosing a rung.** A reader that chooses rungs does so each frame for each ladder, from the
camera of the view that draws its scene: the main view, or a `scenes:` entry's or a mount's
viewport.

- **The distance** d is from the eye: for a mesh's ladder, to the sphere round the node's bounding
  box in the world; for a ladder of subtrees, to its box in its own frame, times its world scale.
  d is at least 0.1.
- **The error on screen** of a rung is e·s·h / (2·d·tan(fov/2)) pixels, where e is the rung's
  error, s the node's world scale (the longest of its world transform's three axes), h the view's
  height in pixels and fov its vertical field of view. In a parallel projection it is e·s times the
  view's pixels per unit, at any distance.
- **The rung drawn** is the coarsest whose error on screen is at most the budget P, or rung 0 when
  none is. A ladder already drawing a rung goes coarser only to the coarsest rung within
  P / (1 + H), and finer only when the rung it draws is past P, so it does not flicker at a
  boundary. libcvc's P is 2 pixels and H 0.15; in a browser, 3.5 pixels and 0.20.
- **The keys.** `<node>.lod.rung` holds the rung a ladder draws (0 the finest) and
  `<node>.lod.rungs` how many rungs it has (for a mesh's ladder, 1 until the coarser rungs are
  made). The reader writes them when they change.

A reader that does not choose rungs draws a mesh's ladder at rung 0, the whole mesh, and a ladder
of subtrees at its coarsest rung with nodes, and writes no keys. libcvc's `arigl` chooses, in a
window, in a terminal and in a browser; with `CVC_ARIGL_LOD=0` it does not, and draws `lod: true`
meshes whole without a warning. **Guide:** §5.4.

## 10. Widgets

A widget is one node of the user interface's tree (§8.4). This section gives what a widget is
(§10.1), the keys every widget takes (§10.2), each built-in type (§10.3), custom types (§10.4),
and what a reader draws on each backend (§10.5). The schema gives each type's keys, as
`$defs/w_<type>`; this section gives what they mean.

### 10.1 What a widget is

An item of a widget list (`$defs/widget`) is one of these.

- **A map whose type is its first known type key** (`slider_int: Speed`). A reader looks for the
  built-in types' keys in the loader's order, which is the order of §10.3
  (`builtin_widget_types()`), and the first of them the map has is its type, wherever it stands in
  the map. So `color:` beside `button:` is the button's colour, not a colour picker, and
  `overlay:` beside `progress:` is the bar's caption, not an overlay window. The type key's value,
  when it is a scalar, is the widget's label. Otherwise the label is empty.
- **A map with `type:`.** A `type:` that names a built-in type wins over the key scan, so
  `{type: tf_editor, color: [...]}` is a transfer-function editor. Its label is the value of its
  type's key when that is a scalar, else `title:`, else `label:`, else `widget:`. A `type:` that
  names any other type makes a custom widget (§10.4), but only when the map has no built-in type
  key: a built-in type key in the map makes it that built-in type.
- **A map with neither** is a group. A map whose only widget key is `children:` is a group with no
  label. A map that is not empty and has neither a type key nor `children:` is a mistake: the
  reader warns that its first key is no widget type, and loads an empty group.
- **A scalar.** `separator`, `windows_menu`, `clock`, `bell` and `spinner` are those widgets
  (`clock` and `bell` are the tray's, below `tray_icon:`). Any other scalar is a text showing it
  as written.
- An item that is a sequence warns, and is an empty group.

Three keys make an item a site rather than a widget, and a reader looks for them first, in this
order: `include:` (a unit's expansion), `load:` (a mounted fragment) and `mounts:` (a slot for
fragments opened at run time). §4.4 and §7 specify them. A map with one of them is that site,
whatever else it holds. The keys of §10.2 that an `include:` site carries, and its `background:`,
`color:` and `context_menu:`, apply to the expansion and replace the unit's own. When the
expansion is a window, the site's `pos:`, `size:`, `layout:`, `frame:`, `closable:`,
`maximizable:`, `maximized:`, `resizable:` and `drag_anywhere:` replace the unit's too, each only
where the site gives it.

Each built-in type's schema entry is a closed map. A key it does not list, other than an `x-` key
(§2.4), is a schema problem (§4.2), and the reader ignores it.

### 10.2 The keys every widget takes

**Schema:** `$defs/widget_common`.

Every widget, of any type, takes the keys of the entries from `id:` to `hover:`. A reader reads
them after the keys of the widget's own type. The entries after them are keys that several types
take with one meaning.

#### `id:`

The widget's stable identity. A reader keys the state a widget keeps between frames on it, under
`tree.<id>`: a window's open state, geometry, maximize and raise request, a grid's track sizes, a
tab bar's selection, a table's sort, a settings editor's search and a transfer-function editor's
view. A type that needs an identity and has no `id:` makes one from its label, its `bind:` or its
place in the tree, as its entry says; that one changes when the document changes around it. A
group with an `id:` scopes its children's identities, so two groups may each hold a button with
the same label.

#### `title:`, `label:`, `widget:`

The label of a widget written with `type:` (§10.1), in that order of preference. A widget written
in the short form takes its label from its type key alone. A tab bar's child also takes its tab
title from `label:` or `title:` (`tabs:`).

#### `tab:`

The child's title in a `tabs:` widget. It means nothing elsewhere.

#### `visible_when:`, `enabled_when:`, `disabled_when:`

Predicates on the read lane (§7.5), evaluated each frame the widget would be drawn.

- While `visible_when:` is falsy, the widget and its subtree are not drawn. A widget that is not
  drawn reads nothing, seeds nothing and fires nothing.
- While `enabled_when:` is falsy, or `disabled_when:` is truthy, the widget and its subtree are
  drawn but disabled: greyed where the backend greys, applying no edit and firing no handler. A
  disabled spinner stands still, and a disabled `text_view:` runs no `on_top:`.
- A predicate that fails hides (`visible_when:`) or disables (`enabled_when:`,
  `disabled_when:`) its widget (§7.5).

#### `tooltip:`

Text the backend shows while the pointer rests on the widget, where the backend shows tooltips.
Text that starts with `(` is an expression on the read lane, computed each frame. An expression
that fails to evaluate is shown as written, and the reader does not warn: a tooltip that starts
with `(` is more likely text than a broken expression. An empty tooltip is none. A heatmap's
tooltip is per cell, a canvas's is the hovered shape's, and a table's does nothing (§10.3).

A tooltip fits the screen. The backend wraps it at spaces, keeps the text's own line breaks, and
cuts a word too long for a line. A tooltip that already fits is drawn as it always was.

- ImGui wraps at the viewport's width, less its margins. Where no side of the pointer has room
  for the tooltip, ImGui moves it inside the viewport. A tooltip taller than the viewport is cut
  at its foot.
- A terminal wraps at its columns, on up to half the screen's rows. When the tooltip needs more,
  its last row shown ends with an ellipsis. FTXUI's rows end at the screen's last row. tvision
  keeps a tooltip that fits its status line there, and puts a longer one on the rows just above
  the line.

`tooltip:` may also be a map. Its `text:` is what the scalar is: text, or an expression. Its other
keys set how the tooltip looks:

```yaml
tooltip:
  text: Drag to move the slice
  max_width: 360          # px, or "N%" of the screen: the text wraps no wider
  font: {family: mono, size: 15, weight: bold}
  color: "#e0e0e0"
  background: "#202428"
  padding: [10, 6]
  image: slice_preview    # a published image, or a URI
```

- **Size.** `width:` and `height:` make the tooltip that wide or that tall. `max_width:` and
  `max_height:` keep it no wider or taller. Each is px at UI size 100%, or `"N%"` of the screen's
  width or height. A tooltip is never larger than the screen, as above: a size past the screen is
  the screen's. With both `width:` and `max_width:`, the smaller wins, and the same for the
  heights. Content taller than the tooltip is cut at its foot.
- **Font.** `font:` takes the forms of a widget's `font:` (below, `$defs/font`): a family's name,
  or a map of `family:`, `size:` (px at UI size 100 %, or a percent), `weight:` (100 to 900,
  `normal` or `bold`) and `style:` (`normal` or `italic`). Each part it leaves out is the font
  around the widget, the one the tooltip is drawn in without a `font:`, and a percent is of that
  font's size. ImGui picks the face as for a widget: the family's bold face from 600, its italic
  face, else the nearest it has. A terminal draws in its own font.
- **Colours.** `color:` is the text's colour, `background:` the fill, and `border:` the border's
  colour, or `none` for no border. Each takes the forms of §10.2 `color:`, including a key's or an
  expression's value, read each frame.
- **Padding.** `padding:` is the px between the border and the content: one number, or `[x, y]`,
  each 0 to 64.
- **Picture.** `image:` is a picture drawn above the text. It is a URI, loaded as an `image:`'s
  is, or the name of a published image. As a map it takes `src:`, `bind:` (a key or an expression
  naming one), `auth:` and `status:`, as `background:` does. The picture is scaled down to fit the
  tooltip's width and the height the text leaves, keeps its shape, and is never enlarged. A picture
  by URI loads only while its tooltip shows. It is fetched for a box as wide as the tooltip's
  `width:` or `max_width:` in px, or 512 px with neither. Until it has loaded, and when it failed,
  the tooltip has no picture.
- **Defaults.** A key left out takes the theme's look. The fill is the `raised` role, the text
  `text`, the border `border`, the padding the `window_padding` metric, and the font `ui`
  (docs/roadmap/ARIADNE_THEMES.md). So a theme styles every tooltip, and a document's map
  overrides one.
- **On a terminal**, a size is cells at the nominal 8 by 16 px a cell (§10.5), and padding is
  whole cells, rounded. `color:` and `background:` replace the inverse video; with neither, the
  tooltip stays inverse. A `border:` that is a colour draws a frame. The picture is drawn in half
  blocks above the text, on at most half the tooltip's rows, or all of them with no text. tvision
  draws a tooltip with options on the rows above its status line, never in the line.
- A key the reader does not know warns. A size, colour or padding it cannot read warns, and that
  key is left out; in `font:` only the part it cannot read is, as in a widget's `font:`. A map with
  neither `text:` nor `image:` is no tooltip.
- A heatmap's and a canvas's tooltip take the map too, and their tokens fill its `text:`.

Joe settled the options' design on 2026-12-26 ("Take all recommended"):
- the map form of `tooltip:`;
- styling through a theme's existing roles, metrics and fonts;
- no default width narrower than the screen;
- `font:` accepted whole now;
- a picture that is never enlarged;
- half blocks on a terminal;
- colours in `color:`'s forms, with role names coming for every colour at once (TH6).

Since TH3 loaded fonts at run time, a tooltip's `font:` takes the forms of a widget's `font:`, and
ImGui draws its family, weight and style.

#### `autofocus:`

A flag. The widget, or the first widget inside it that can take keyboard focus, takes it when it
appears: on the first frame it is drawn, and again each time it is drawn after a frame without it.
It does not hold the focus. With several in one frame, the last one drawn wins. A backend with no
keyboard focus ignores it.

#### `font:`

**Schema:** `$defs/font`.

The font the widget and everything inside it are drawn in. Each part the widget leaves out is the
font around it: the nearest `font:` above it, and at the top the UI font.

- A name is the family: `ui` (the UI font), `mono` (the monospace font, which a rich text's code
  is drawn in) or an installed family's name, such as `Liberation Sans`. An installed family is
  one whose files are in the host's font directories: its own fonts, and those of cvcpkg's
  `liberation-fonts` beside it (Liberation Sans and Liberation Mono). System fonts are not looked
  up by name.
- A map takes any of `family:` (a name, as above), `size:` (px at UI size 100 %, or a percent of
  the size around it, such as `"125%"`), `weight:` (100 to 900, `normal` or `bold`; from 600 the
  family's bold face) and `style:` (`normal` or `italic`).
- A face the family has no file for is the nearest it has: bold for bold italic, then upright,
  then its regular face. A rich text inside it draws its bold and italic runs in the family's own
  faces where it has them, synthesized where it has not, and its code in the monospace font.
- A family no font directory has keeps the font around it, at the widget's size; the backend warns
  once.
- A value the reader cannot read warns and is left out: a name that is a number (a size is
  `{size: N}`), a size not above 0, a weight outside 100 to 900, a style other than `normal` or
  `italic`, or another key. On a custom type `font:` is one of its props, its handler's to read
  (§10.4), as `background:` is.
- A tooltip's `font:` (`tooltip:` above) takes the same forms, inside the widget's font.
- A terminal draws in its own font and ignores `font:`.

#### `repeat:`

A count, or `{children: KEY}`, worked out every frame. The widget is a template drawn once per
instance.

- **A count** is a number, a state key holding one, or a read-lane expression giving one: that
  many instances. A count below 0 is 0. A count past 4096 is 4096, and the reader warns. A count
  that fails to evaluate warns once and keeps the last count it gave, or 0 when it never gave one.
- **`{children: KEY}`** draws an instance per child of the state key `KEY`, in name order. `KEY`
  is resolved as a `bind:` is, through a `link:` hole too (§7.3). A key that is not there, or has
  no children, draws no instances. Past 4096 children the rest are left out, and the reader warns.
  `KEY` MUST be a state key: an expression, or a map without `children`, warns, and the widget is
  drawn once, not repeated. Another key in the map warns and is ignored.
- A frame draws at most 16384 instances across all its repeats; past that the rest are skipped,
  and the reader warns.
- Each instance is drawn under an identity of its own, so the backend keeps instances' edits
  apart: a count's instance under its index, a child's under the child's name. A child added or
  taken out leaves the other children's instances, and what the backend keeps for them, as they
  were. State a type keeps under `tree.<id>` is shared by the instances unless `id:` holds `{i}`
  or `{key}`.
- In each instance, `{i}` is its place this frame, from 0, and `{key}` is its child's name, or
  under a count its index again. The reader replaces both, in the instance and in its children
  and its context menu's items, in: `id`, the label, `bind`, `on`, `visible_when`,
  `enabled_when`, `disabled_when`, `tooltip` and the pointer handlers; a chart's `series:` binds
  and labels, `cursor:`, `log_y:` and `pick:`; a heatmap's `pick:`; a canvas's `pick:`, `pointer:`,
  `status:` and `view:`; a `text_view:`'s `on_top:`; a
  `message_input:`'s `hint:`, `send:` and `on_change:`; a list's `current:`, `on_add:` and
  `on_remove:`; a tab bar's titles; a settings editor's `root:` and `filter:`; computed
  `options:`; a progress bar's or a plot's `overlay:`; `src:`, `status:`, `poster:`, `badge:` and
  `emoji:`; `runs:` (a key or an
  expression, or each written run's `text`, `href`, `on_click` and `tooltip`) and `on_link:`;
  `icon:` (a button's, or each source of a menu item's icon set) and `selected:`; a `color:` from
  a key or an expression; a `background:`'s `src`, `bind`, `status` and `color` from a key or an
  expression; a table's `rows:` and column labels; and a `load:` site's `name:`, `link:` holes and
  scope (§7.2). A table's cells keep their `{i}`, which is the table's row. Static `options:`,
  `values:`, `def:`, `default:` and a custom type's props keep `{i}` and `{key}` as written.
- A `repeat:` inside a repeated widget is not nested: its instances' `{i}` and `{key}` are its
  own, and the outer instance's do not reach it. The reader warns about such a `repeat:`, except
  inside a repeated `load:` site, whose fragment's repeats are its own.

#### The pointer handlers

`on_click:`, `on_hover:`, `on_hover_end:`, `on_drag:`, `on_drag_start:` and `on_drag_end:` are
actions (§7.5) the reader queues when the backend reports the pointer on the widget's item.

- `on_click:` runs once per click; `on_hover:` each frame the pointer is over the item; `on_drag:`
  each frame the item is dragged; `on_drag_start:` and `on_drag_end:` once each, when a press on
  the item begins and ends; `on_hover_end:` once, in the frame after the last one the item was
  hovered or drawn.
- A program gets an `event` dict: `x` and `y`, the pointer in the item's own pixels from its
  top-left; `dx` and `dy`, the drag this gesture; `button`, from 1, 0 for none.
  `on_hover_end:` gets no `event`, and neither does a bare name, which is handed to the host.
- A disabled widget fires none of them.
- A click is the innermost taker's. A widget that takes clicks of its own (a button, a field, a
  picture that opens full screen, a heatmap's cell, a canvas with a handler or a `pick:`, a
  table's header, a link, a widget with an `on_click:` of its own) keeps a click on it, and a
  group around it does not get that click.
- On a group with `on_click:`, `on_hover:`, `on_hover_end:` or `hover: highlight`, the item is the
  whole group, where the backend can make a group one item; elsewhere it is the group's last
  widget.
- A heatmap's `on_click:` and `on_hover:` are per cell; a canvas's carry its own fields as well,
  and its drag handlers name the shape the press began on (§10.3); a table's do nothing.

#### `hover:`

`highlight` draws a group lit while the pointer is over it, and makes the group one item (above).
`none` is the default. Any other value warns and is ignored. It means nothing on a widget that is
not a group.

#### `bind:` and the starting value

`bind:` is the state key a widget reads and, for most types, writes. It resolves by the bind rule
(§7.1) in the scope the widget stands in. On a type that writes its key it is a state path. On a
type that only reads (a text, a spinner, a progress bar, a plot, a `text_view:`, a picture's name,
a window's title) it may instead be an expression, text that starts with `(`, computed on the read
lane each frame. A type that needs a `bind:` and has none warns at load; each entry says whether
its type does.

A key is **unset** when it holds no value, or holds the empty string. When a widget that writes
its key is drawn and the key is unset, the reader writes the widget's starting value there: its
`def:` or `default:`, else the type's own (each entry says which). This is a write the walk makes
itself (§6). `state:` and `init:` run before the first walk, so their values win (§8.3).

#### Commits and `on:`

A widget writes its key in the walk when its edit commits (§6):

- a checkbox, a menu toggle, a choice, a tab and a list row on the edit;
- a text field on Enter, and when the focus leaves it;
- a slider on every change while it is dragged, then once at the end of the drag (or on each key
  step); with `commit: release`, only at the end;
- a colour picker and a transfer-function editor as their entries say.

After the write, the reader queues the widget's `on:`, so the program sees the new value. `on:`
runs once per commit, never once per frame of a drag. On a widget that has no value (a button, an
action menu item, a tray icon) `on:` runs when it is clicked. An `on:` is a program, or a bare name
handed to the host (§7.5).

#### `children:`, `items:`

The widgets a container holds. A group, a panel, a window, an overlay and a tab bar take
`children:`. A menu takes `items:`, else `children:`; a menu bar `children:`, else `items:`; a
tray icon `items:`; a custom widget `children:`, else `items:`. Where a type takes both and both
are given, the reader reads the one it prefers and ignores the other.

#### `context_menu:`

**Schema:** `$defs/context_menu`.

The menu a right-click, a long press, the Menu key or Shift+F10 opens over a window, an overlay, a
group, a panel, a table, a tree, a canvas or a custom widget (a viewport). Its items are a menu's
`items:`; written as `{id, items}`, its `id` names it for other documents' `contributes:
context_menus:` (§8.4). On any other type the reader warns and ignores it.

- Of the menus around the widget under the pointer (or with the focus), the innermost opens. Over a
  widget with entries of its own (a field's Cut, Copy and Paste, a text's Copy, a picture's Save
  image...), those come first and the items follow under a rule; over any other widget the items
  are the menu. The document's menu does not reach into a window: a window without a menu of its
  own adds none over its widgets.
- Its items' programs and predicates see an `event` dict, taken when the menu opens: `on` (`group`,
  `window`, `main`, `table`, `tree`, `canvas`, or a custom widget's type), `id`, `menu`, `via`
  (`pointer`, `touch` or `key`), `px` and `py`, and over a scene view the pick at that point
  (`node`, `hit`, `x`, `y`, `z`, `i`, `j`, `k`, `value`, `axis`, `view`, `mods` as strings, and
  `tags` as a list).
  Every field is always there; over a widget that is no scene view, `hit` is `"0"` and the others
  empty. A table's adds its row (`row`, `key`), a tree's its node (`key`, `path`, `name`,
  `depth`), a canvas's the shape under the pointer and its point (`shape`, `cx`, `cy`).
- In a `repeat:`, `{i}` reaches its items. A menu opens only when it has items, its own or added.

#### `background:`

**Schema:** `$defs/background`.

What a window, an overlay, a group, a panel or a canvas draws behind its content. On any other
type the reader warns and ignores it.

- A scalar is a picture: a URI, loaded as an `image:`'s is, or the name of a published image. A
  list `[r, g, b]` is a fill. A map takes `src:`, or `bind:` (a key or an expression naming one),
  `auth:`, `status:` and `color:` (a fill, as §10.2 `color:` takes one, under the picture).
- `fit:` is `cover` (the default), `contain` or `fill`; another value warns and is `cover`.
  `opacity:` is 0 to 1 (1). Until the picture has loaded, or when it failed, no picture is drawn.
- A window's background fills its inner area. A group that is a grid's cell fills its cell.
  Another group's fills the area the group takes, at least its `size:`. A canvas's fills its box,
  under its shapes.
- `terminal:` says what a terminal draws: `behind` (the default; the picture dimmed under the
  content), `banner` (the picture as a row `banner_rows:` tall, 1 to 60, default 6, above the
  content) or `none`. Another value warns.
- A map with no `src:`, `bind:` or `color:` warns: it draws nothing.

#### `color:`

**Schema:** `$defs/color`, and `$defs/option_colors` on a radio.

The colour of a `text:`'s text, a `button:`'s or `menu_item:`'s label, and a radio's caption,
options and mark. On the colour picker, a `tf_editor:` and a custom type `color:` is that type's
own key; on any other type the reader ignores it.

- A colour written in the document is `[r, g, b]` (each 0 to 1), `"#rrggbb"`, `"#rgb"`,
  `"r,g,b"`, or `c0` to `c7` (the chart's eight colour slots). `none` is the widget's own colour.
- `{bind: key}` takes the key's value each frame. Text that starts with `(` is an expression on
  the read lane, computed each frame. A key's or an expression's value is a colour in the same
  forms; `""`, `none`, `default` or nil is the widget's own colour.
- On a radio a list, written or from a key or an expression, gives each option its own colour. On
  the other types a list's first colour is used.
- A `color:` in none of these forms warns at load, and the widget keeps its own colour. A key or
  an expression whose value is not a colour draws the widget's own colour, and warns once.

### 10.3 The built-in types

The 39 types the loader builds, one entry each, in the loader's order (`kBuiltinWidgetTypes`,
`$defs/typed_widget`). Each is parsed in load step 7 and drawn in each frame's walk (§6). What an
entry says a type draws on a backend that cannot draw it is §10.5's rule applied.

#### `group:`

**Schema:** `$defs/w_group`.

A container: its `children:`, laid out by its `layout:`. It draws nothing of its own. Its label is
not shown; it titles the group as a tab and names it as a grid.

- `layout:` `kind:` `vertical` (the default) stacks the children. `horizontal` and `grid` put
  them in cells, a cell per child and per instance of a repeated child. A child that
  `visible_when:` hides takes no cell, so the cells after it move up.
- `col_widths:` and `row_heights:` size the tracks. Each is an extent: px; `"N%"`, a share; a
  number between 0 and 1, a share of that percent; or `0` or `auto`, the content's size.
  `borders:` draws the seams between cells: `inner`, `outer`, `all` or `none` (the default), in its
  `color:`. In a window that fits its content (no `size:`), a cell right of a share column does
  not widen the window: a widget there wider than its cell (a tab bar's full titles) is cut to it.
- With `layout: {resizable: true}` the user drags the seams. With `row_heights:` the grid is a
  stack of panes, whose heights persist at `tree.<id>.tracks`; otherwise its column widths persist
  at `tree.<id>.columns`. Each is comma-separated px, one entry per track, 0 for a track left at
  its authored size. `<id>` is its `id:`, else its label, else one made from its place in the
  tree. The reader seeds the grid from the key before it opens, and writes back what the user
  dragged.
- `size:` is the least area its `background:` takes. It does not size the children.
- `scroll: true` draws the children in a region as wide as the line and as tall as the room left
  below it in its window (in a grid's cell, the window's, less the cell's padding), which scrolls
  them on its own, so the window does not scroll for them. In a window that fits its content the
  children are drawn inline. A backend with no such regions draws them inline.
- `background:`, `context_menu:`, `hover:` and the pointer handlers are §10.2's.

**Guide:** §5.3, §5.12, §5.19, §7.1.

#### `menubar:`

**Schema:** `$defs/w_menubar`.

The main menu bar. The document's `menubar:` block is one (§8.4). Its `children:` (else `items:`)
are its menus, its tray icons (`tray_icon:`, `clock`, `bell`) and, when placed there, the Windows
menu. It draws, in order: its own menus; the menus its document's `contributes:` names that it has
not got (§8.4); the menus of the running applications (guide §5.25); the Windows menu, unless the
document placed it (§8.4); then the tray at its right end. The tray holds its icons in the order
written, then the icons of the running applications that hold `extend.tray`, then the bell and the
clock where they are not placed.

- `collapse:` is `auto` (the default: the menus fold into one menu, titled `≡`, when they and the
  tray do not fit), `never` or `always`. A flag means `auto` (true) or `never` (false). Another
  value warns and means `auto`.
- The clock and the bell are the document's first bar's only.
- A menu bar inside a mounted document is not drawn as a bar: it is that application's menu in the
  outer document's bar (guide §5.25).
- A nested application's menu is drawn in its parent's application menu, not in the bar (guide
  §5.25).
- The top-level `app_menus:` (§8.4) places the applications' menus: the bar (the default), none,
  or a menu of the bar, with `app_menu:` and `app_menus` entries in it.

**Guide:** §5.22, §5.23, §5.25.

#### `menu:`

**Schema:** `$defs/w_menu`.

A menu titled by its label: in a menu bar, in another menu (a submenu), or in a context menu. Its
`items:` (else `children:`) are drawn while it is open: menu items, menus, separators, the Windows
menu, or any widget.

- A menu straight in the document's bar whose title is the Windows menu's takes the Windows
  menu's items after its own, under a rule, in place of a second menu of that title.
- A menu straight in a bar also takes the items the documents it loads add to its title
  (`contributes: menus:`, §8.4), after its own.
- Its title may be an expression (text that starts with `(`), computed each frame in its scope as
  a menu item's label is, with `{i}` filled in under `repeat:`; one that fails is shown as written.
- `role: app` marks the application's own menu: in a mounted document's bar its items go straight
  into the application's menu, first, with no submenu of their own (guide §5.25). Alone it is an
  ordinary menu. Another role warns and is ignored.

**Guide:** §5.9, §5.30.

#### `menu_item:`

**Schema:** `$defs/w_menu_item`.

One item of a menu, of two kinds.

- **A toggle**, with `bind:`: a tick showing the key as a flag. A click writes `1` or `0`, then
  queues `on:`. `def:` (a flag, default false) seeds an unset key. A toggle bound to a window's
  `tree.<id>.open` keeps that window out of the Windows menu (§8.4).
- **An action**, without `bind:`: a click queues `on:`. One with neither `bind:` nor `on:` warns,
  and does nothing. Its label may be an expression, text that starts with `(`, computed each frame;
  one that fails is shown as written.
- An action's `key:` names one of its document's `keys:` bindings: its key is shown after the
  label (dimmed, in parentheses, where the document that loads it or the backend keeps the key, or
  it does not hold `delegate.keys`), and with no `on:` picking it runs the binding's. A name no
  binding has warns once. `section:` and `order:` sort it among a `contributes:` menu's items.
- An action's `icon:` is drawn before its label, where the backend draws menu icons: a picture (a
  URI, fetched as an `image:`'s is, a published image's name, or an expression giving either); a
  list of `{src, size}`, of which the reader draws the size that fits the line; or `{bind: KEY}`,
  a set a program wrote at `KEY.<n>.src` and `KEY.<n>.size`. A set with nothing to draw yet shows
  the label's first letter. Elsewhere the label stands alone. An `icon:` of another shape warns.
- `color:` tints its label (§10.2).

**Guide:** §5.3, §5.26, §6.8.

#### `window:`

**Schema:** `$defs/w_window`.

A window, titled by its label, its `children:` its body, laid out by `layout:` as a group's is. Its
identity is its `id:`, else its label. §8.4 (`windows:`) gives where a window opens and its keys
`tree.<id>.*`.

- **Open.** `tree.<id>.open` `0` means the window is not drawn at all. A window that is `closable:`
  (the default) has a close button, which writes `0`, and seeds the key with `1`. A window with
  `closable: false` has no close button, and is closed only when something writes `0`.
- **Title.** `bind:`, a key or an expression, gives the title shown when its value is not empty.
  The identity does not change with it.
- **Place.** `pos:` is `[x, y]` in px from the work area's top-left, below a main menu bar: where
  the window first opens.
- **Size.** `size:` is `[w, h]`, or `{hint, min, max}`, each axis an extent; a percent is of the
  view. A window with no size fits its content each frame, within `min:` and `max:`, until the user
  resizes it: then it keeps the size they gave it. Content that does not fit scrolls.
- **Geometry.** The window's place and size, as the backend reports them, persist at
  `tree.<id>.geometry`, and seed the window when it is next drawn, so a place the user gives it
  holds. While it is maximized they are not written.
- **`resizable:`** (default true): the user resizes the window by an edge or a corner.
- **Moving.** The user moves the window by its title bar (a terminal's: its title row or frame). A
  drag over its body is the body's: over a text, a selection (guide §5.28). **`drag_anywhere:`**
  (default false): the window also moves when dragged from anywhere in its body, and a drag over
  its texts moves it rather than selecting. A backend whose windows move only by their chrome
  ignores it.
- **`maximizable:`** (default true): a button fills the window to the screen under the menu bar,
  and back. The state is `tree.<id>.maximized`, `1` or `0`, which a document may write.
  `maximized:` is the state while that key holds nothing: `true`, `false` (the default), or
  `phone`, maximized only where the view is a phone's (under 500 logical px on its short side).
  Another value warns. A window that becomes maximized comes to the front.
- **Raise.** A `1` written to `tree.<id>.raise` brings the window to the front, once, with the
  focus (§6.1); the reader empties the key. A raise of a mounted application's window, whoever
  writes it, gives the focus only as §6.1 rule 2 allows (a document gives the focus with
  `(app-focus AS)`), and while a modal prompt shows the window comes forward behind it.
- **`modal:`** (default false): while the window is open, every other window of the document, its
  menu bar and its main view are drawn disabled, and the window comes to the front with the focus
  the frame it opens (§6.1, rule 5). A mounted application's comes only when that application has
  the focus or §6.1 rule 2 allows; until then it is held, not drawn. Of several open, the one
  opened last takes the input. One of the Runtime's dialogs (`message_box:`, `file_dialog:`) is
  over it.
- `frame: {border}` is the border's width in px. `background:` and `context_menu:` are §10.2's.
- A repeated window is listed in the Windows menu once per instance, under the title that
  instance shows.

**Guide:** §5.8, §5.9, §5.12, §5.32.

#### `progress:`

**Schema:** `$defs/w_progress`.

A read-only bar: the number at `bind:` (a key or an expression) placed in [`lo`, `hi`], 0 and 1 by
default, and clamped to its ends. An empty value is `lo`; text that is not a number reads as 0.

- `overlay:` is a key or an expression whose text is drawn over the bar. Without one, the bar shows
  its percent.
- A missing `bind:` warns. `lo` >= `hi` warns, and the bar stays empty.
- Without a bar of its own, the backend shows `label: [########------------] 40%`.

**Guide:** §4.

#### `plot:`

**Schema:** `$defs/w_plot`.

A read-only line graph of the comma-separated numbers at `bind:` (a key or an expression), oldest
first. An item that is not a finite number is skipped.

- The vertical range is [`lo`, `hi`]. With `lo` >= `hi` (both 0 by default) it is fitted to the
  numbers.
- `overlay:` is a key or an expression whose text is the graph's caption. `height:` is its height
  in px, 60 by default; one not above 0 warns and is 60.
- Its title may be an expression (text that starts with `(`), computed each frame in its scope as
  a menu item's label is, with `{i}` filled in under `repeat:`; one that fails is shown as written.
- A missing `bind:` warns.
- The core draws it on the canvas's primitives (Backend::canvas), the line's width less its label;
  the value nearest the pointer is read out. A backend that draws no picture shows a text
  sparkline of the last 32 numbers, the newest and the range.

**Guide:** §4.

#### `chart:`

**Schema:** `$defs/w_chart`.

Read-only curves: several series, each with its own x, with bands, gaps, markers, a log y axis
and a play-head.

- **Its title** may be an expression (text that starts with `(`), computed each frame in its scope
  as a menu item's label is, with `{i}` filled in under `repeat:`; one that fails is shown as
  written. The title as written, not its text, names the chart: what it reads never resets the
  series its legend hides.
- **Series** come from the subtree at `bind:` (`<bind>.s.<i>.{label, x, y, lo, hi, style}`, and
  markers at `<bind>.m.<j>.{x, label, kind}`) and then from each `series:` entry: a key, or
  `{bind, label, style}`. A series is a subtree with `y` and any of `x`, `lo` and `hi` (a band),
  `label` and `style`, or a key holding comma-separated numbers (its y; its x 0, 1, 2, ...). An
  empty or unreadable item is a gap. An entry's `label` and `style` win over the subtree's own.
- **`style`** holds a line (`solid`, the default; `dashed`, `dotted`, `points`), a colour slot
  (`c0` to `c7`) or `#rrggbb`. A series with no colour of its own takes its place in the list.
- **`log_y:`** is a flag, or a key or an expression read each frame. On a log axis a y at or below
  0 is a gap.
- **Markers** are a vertical rule at `x` with its label: `kind` `best`, `elbow`, `plateau` or
  `note` (the default).
- **`x_time:`** is `utc` or `local` (any case), a flag (`true` is `utc`), `none`, or a key or an
  expression read each frame whose value is one of those. With it every x is Unix seconds, ticked
  on a time step in that zone and read out as a time; without it x is plain numbers. A value that
  is not a scalar warns and is ignored.
- **`x_span:`** is an x window: a number above 0 (one that is not warns and is ignored), or a key
  or an expression read each frame. The x axis then spans exactly the last `x_span` ending at the
  newest x of any series, whatever the data's extent, and only what lies in it is drawn, read out
  or picked; y fits it. A line crossing an edge is drawn to the edge. A value that is not a number
  above 0 shows everything.
- **`x_view:`** is a key holding the window's view: `<x_view>.span`, a number above 0, wins over
  `x_span:`; `<x_view>.hi`, a number, is the window's right edge in place of the newest x.
- **`x_zoom:`** (a flag, default false): the wheel over the plot zooms the window's span by 1.25 a
  notch, about the pointer's x (keeping the right edge on the newest x while the window follows
  it), between a thousandth of the data's x extent and all of it; a drag pans it, holding it still
  until its right edge reaches the newest x; a double-click follows the newest x again. The view
  is written to `<x_view>.span` and `<x_view>.hi` (empty while following), or kept by the runtime
  for the chart without `x_view:`. The wheel over a chart with `x_zoom` does not scroll its
  window.
- **`overview:`** (a flag, default false) makes the chart a range selector: the whole x extent
  (series uncut; no y axis, legend, markers or cursor; `height:` 48 by default) under a brush over
  the window. A drag on the brush moves it, a drag on an edge (within 6 px) resizes it, a press
  elsewhere centres it there first, and a double-click follows the newest x; the brush stays within
  the data's extent, at least a thousandth of it wide, and the view is written as `x_zoom:`
  writes it. One without `x_view:` warns. Its text form is a line: the brush's range of the
  data's.
- `legend:` is `top` (the default), `right` or `none`; another value warns and is `top`.
  `x_label:` names the x axis. `cursor:` is a key or an expression whose value is the x of a
  vertical play-head. `height:` is px, 160 by default; one not above 0 warns and is 160.
- **`pick:`**: a click writes the x nearest it of a shown series to the `pick:` key, then queues
  `on:`. Without `pick:`, `on:` never runs.
- A chart with neither `bind:` nor `series:` warns, and draws nothing. A `series:` entry with no
  bind warns and is skipped. A series whose x and y, or whose band, differ in length, a style
  word not known, and a marker kind not known each warn once.
- The core lays the chart out and draws it on the canvas's primitives (Backend::canvas): the
  legend on top a canvas of its own above the chart's, the line's width. A backend that draws no
  picture shows a heading with the x range (the time range, with `x_time:`; the window's, with
  one), a 32-column sparkline per series on the shared axes with its newest value and range, then
  a line per marker and for the cursor.

**Guide:** §4.

#### `settings:`

**Schema:** `$defs/w_settings`.

An editor for every key under `root:`, a key or a list of them, each drawn from the key's metadata
(its comment, and the properties `access`, `unit`, `min`, `max`, `scale`, `type`, `choices` and
`default`). The label, when not empty, is drawn above it.

- **The editor a key gets:** a read-out for a read-only key or `access: telemetry`; a combo for
  `choices`; for a `type`, a checkbox (`bool`), an integer (`int`), a number (`number`) or a text
  field (anything else). Without a type, a key with a `unit`, or with a `min` and a `max`, whose
  value is a number gets: with no unit, a checkbox when its range is 0 to 1 and an integer
  otherwise; with a unit of `tick`, an integer; with any other unit, a number, its unit after it.
  Any other key gets a text field. A number or an integer with a `min` and a `max` is a slider
  over them, moving by ratio when `scale` is `log`, or when it is not `linear` and the range is
  positive and spans 100 times or more.
- **The tooltip**, where the backend shows tooltips (§10.5), gives a key's path, its description
  (its comment), its unit, its range, its default, and when a change applies, from `access`:
  `knob` at once, `build` when next built, `command` as an input, `telemetry` never (read-only).
- **Branches** under a root are groups: the keys first, in name order, then the branches.
  `groups:` lists branches to put first among their siblings, each a key, `{key: title}` or
  `{key: {title, help, open}}`. A branch with nothing shown under it is left out.
- `filter:` keeps the keys whose path under the root matches one of its patterns (a glob with
  `*`, `?` or `[...]`, else a substring) and none of those starting with `-`. `search: true` adds a
  search box, its text at `tree.<id>.search`. `readouts: false` leaves out read-only keys. `open:
  true` opens every group at first. `<id>` is its `id:`, else one made from its label and roots.
- **Writes** go as any bound widget's (§10.2): `commit: release` makes its sliders write once,
  at the end, and `on:` runs after each committed write and each reset. A key whose value is not
  its default (its `default` property, else the value the editor first saw) offers a reset. A
  value the key's kind does not take is not written, and warns once.
- It lists at most 2000 keys and 32 levels, and warns once where it cuts.
- No `root:` warns, and it shows nothing. A `groups:` entry naming no key warns and is skipped. A
  `root:` or `filter:` entry that is not text warns and is skipped.
- Without an editor of its own, the backend draws a flat list of its own widgets.

**Guide:** §4.

#### `overlay:`

**Schema:** `$defs/w_overlay`.

A window under another name. A reader reads and draws it exactly as a `window:`: its keys, its
state at `tree.<id>.*` and its place in the Windows menu. Documents put windows over the scene
under it (§8.4, `overlays:`).

**Guide:** §5.8.

#### `panel:`

**Schema:** `$defs/w_panel`.

A group under another name. A reader reads and draws it exactly as a `group:`.

**Guide:** §5.3.

#### `text:`

**Schema:** `$defs/w_text`.

Text, in one of three forms.

- **A caption:** `text: Hello` shows its label.
- **A value:** with `bind:` (a key or an expression), it shows `label: value`, or the value alone
  when the label is empty.
- **Rich text:** with `runs:`, a paragraph of styled runs and links (below).

`color:` tints it (§10.2). `emoji:` names a key holding a map of shortcode names to picture URIs
or to text. Each `:name:` the map names, 1 to 64 of `A-Z a-z 0-9 _ + -` between two colons not
joined to a letter, digit or `_` outside them, is drawn as that picture, one line tall, where the
backend can put a picture in a line. A name whose value is not a URI is replaced by that text. A
name the map does not have stays as written, and so does a picture's name where the backend
cannot draw it in a line. Names are looked up as written, then in lower case.

**`runs:`** is a list written in the document, a key holding such a list, or an expression giving
one. A run is a string, or `{text, style, href, on_click, tooltip}`.

- `style` holds words among `bold`, `italic` and `code`; a word the reader does not know is
  skipped. `href` makes the run a link. `on_click` makes it a link that runs that action. `tooltip`
  is what the link shows while hovered or focused, else its `href`.
- Runs from a key or an expression are data: their `on_click` never runs, so text that came from
  elsewhere cannot carry a program.
- `on_link:` runs when a link with no `on_click` of its own is activated, with `event.href`,
  `event.text`, `event.index` (the run's place) and `event.link` (the link's, counting links
  only). A link activated with no handler warns once.
- A click on a link is the link's, not the text's `on_click:` nor a group's around it.
- The label, when not empty, comes first, as `label: `. `wrap:` (default true) wraps at the spaces
  between words; false breaks only at `\n`. `max_lines:` N keeps N lines, the last ending in an
  ellipsis. `size:` N is the widest in px it wraps at. These four keys apply only with `runs:`.
- At most 4096 runs and 256 KiB of text are drawn. A run that is neither a string nor a map warns
  and is skipped, and so does a `runs:` of another shape.
- A backend MAY draw a box for a character its font has no glyph for (libcvc's ImGui backend
  does). When it does, the reader warns once a document, of the first such character: the warning
  names the text by its label and the character as `U+` and at least four hexadecimal digits
  (`U+1F600`). A mounted document warns on its own.
- Without rich text, the backend shows the runs' text on one line, and its links do nothing.

**Guide:** §5.3, §5.11, §5.20, §5.26.

#### `checkbox:`

**Schema:** `$defs/w_checkbox`.

A tick bound to a key as a flag. It reads the key's value as a flag: the spellings of §2.2, `t`
and `f`, or any other integer, true when it is not 0. A click writes `1` or `0`, then queues
`on:`. `def:` (a flag, default false) seeds an unset key. A missing
`bind:` warns.

**Guide:** §4, §5.3.

#### `slider_int:`

**Schema:** `$defs/w_slider_int`.

An integer slider over [`lo`, `hi`], 0 and 100 by default. It writes as §10.2 says. `def:` (0)
seeds an unset key.

- `range: key` takes the range from the bound key's `min` and `max` properties, read each frame,
  each falling back to `lo:` or `hi:` while the key has none. Another `range:` warns, and `lo:` and
  `hi:` apply.
- `commit:` is `live` (the default) or `release`; another value warns and is `live`.
- A missing `bind:` warns. `lo` >= `hi` warns.

**Guide:** §4, §5.3.

#### `slider_float:`

**Schema:** `$defs/w_slider_float`.

A number slider over [`lo`, `hi`], 0 and 1 by default, keyed as `slider_int:` is. `def:` (0)
seeds an unset key. `fmt:` is the printf format of its value (`%.3f`).

- `log: true` moves the handle by ratio rather than by difference. It needs `lo` > 0: otherwise it
  warns, and the slider is linear. A backend without one draws the linear slider.
- `range:`, `commit:` and the warnings are `slider_int:`'s.

**Guide:** §4, §5.3.

#### `combo:`

**Schema:** `$defs/w_combo`.

A drop-down choice of `options:`.

- `options:` is a list, or an expression (a string) giving one, evaluated each frame.
- `values:` is a list parallel to a written `options:`: the key holds `values[i]` for option
  `i`. Without it the key holds the option's text.
- `default:`, else `def:`, seeds an unset key; without either, the first value seeds it.
- The option shown is the one whose stored value the key holds. A key holding none of them shows
  the first, and is not written.
- A pick writes the option's stored value, then queues `on:`.
- With no options to show it draws nothing.
- Warnings: no `bind:`; no `options:`; `values:` beside a computed `options:` (the values are
  ignored); `values:` and `options:` of different lengths (the values are ignored).

**Guide:** §5.3.

#### `radio:`

**Schema:** `$defs/w_radio`.

The same choice as `combo:`, with the same keys and behaviour, its options shown stacked. `color:`
colours it, or each option with a list (§10.2). A backend with no radio buttons draws it as a
combo.

**Guide:** §5.3, §5.26.

#### `radio_row:`

**Schema:** `$defs/w_radio_row`.

A `radio:` with its options side by side.

**Guide:** §5.3, §5.26.

#### `input_text:`

**Schema:** `$defs/w_input_text`.

A one-line text field bound to a key. While it is not being edited it shows the key's value. It
writes on Enter, and when the focus leaves it, then queues `on:`.

- `default:`, else `def:`, seeds an unset key; without either the key is written empty.
- `password: true` shows a mask in place of each character, never the text itself. It is masking
  only: the key holds the text as any field's does.
- A missing `bind:` warns.

**Guide:** §5.10.

#### `input_int:`

**Schema:** `$defs/w_input_int`.

An integer field bound to a key. On a commit the text is read as an integer; text that does not
start with one keeps the current value. When `lo` and `hi` differ (both 0 by default) the value is
clamped to [`lo`, `hi`]. It is then written, and `on:` queued. `def:` (0) seeds an unset key. A
missing `bind:` warns, and so does `lo` > `hi`.

**Guide:** §4.

#### `tf_editor:`

**Schema:** `$defs/w_tf_editor`.

A transfer-function editor bound to a key holding a `cvc::tf::model` as text
([TRANSFER_FUNCTIONS.md](TRANSFER_FUNCTIONS.md)).

- An unset key is seeded with `default:` (a model, as text or a map), else the preset `preset:`
  names, else the default model; `color:`, `alpha:`, `isocontours:`, `domain:`, `opacity_cubed:`
  and `resolution:` then replace those parts. A `default:` or a part that does not parse warns,
  and the seed is made without it.
- A key whose model does not parse warns once, and the editor shows the last good model.
- An edit that changes the model writes the model's text, then queues `on:`. An edit that leaves
  the model as it is writes nothing. `interactive_updates:` (default true) commits on every frame
  of a drag; false commits at the release only.
- It reads the overlays published beside the model (the data range, a histogram, a contour
  spectrum, a contour tree, an interval), or at the keys `range:`, `histogram:`,
  `contour_spectrum:`, `contour_tree:` and `interval:` name.
- Its view (the layers shown, the zoom) persists at `tree.<id>.view.*`, `<id>` its `id:`, else its
  label, else `tf_editor`. `layers:` (`histogram`, `contour_spectrum`, `contour_tree`),
  `show_color:`, `show_opacity:`, `show_isocontours:`, `log_histogram:` and `info:` set the first
  view. `height:` is its height in px.
- No `bind:` warns, and the widget draws a text saying so. A layer or a preset not known warns.
- The core draws it on canvas primitives (a zoom strip, the canvas, an axis), with its right-click
  menu, popups and tooltips through the backend's calls; a terminal adds rows of sliders, colour
  pickers and buttons under its picture. A backend that draws no canvas, or a terminal without
  colour, gets the whole editor composed of those rows.

**Guide:** §5.4.

#### `image:`

**Schema:** `$defs/w_image`.

A picture: an image the host published, or a picture by URI. Its name is the value at `bind:` (a
key, or an expression) when that is not empty, else `src:` (text, or an expression). A name that
starts with `http://`, `https://`, `file://`, `cvc://` or `state://` is a URI; any other names a
published image.

- **By URI** the picture loads off the frame, through the host's network and its allowlist, with
  the credential `auth:` names. Until it loads the widget shows a placeholder of its box; a failure
  shows a darker one, says why in its tooltip, and is tried again later. `status:` names a key the
  reader keeps `loading`, `ready` or `failed` in, with the reason at `<key>.error`.
- **`size:`** is a width in px (the height follows the picture; 256 by default), `"N%"` of the
  width the widget has on its line, or `[W, H]`, a box (`H` may be `auto`). `fit:` fills a box:
  `contain` (the default), `cover` or `fill`. `shape:` is `rect` (the default) or `circle`.
  `max_height:` keeps a picture whose height follows its shape no taller, narrower instead.
- A URI naming a video (`.mp4`, `.webm`, `.mov`, `.m4v`) plays as a decorative video: silent,
  looping, by itself (`video:`).
- `fullscreen: true`: a click on the picture shows it alone, filling the view, until Esc or a click
  on it. `badge:`, text or an expression, is a label drawn over the picture, dimmed under it.
  `save: false` leaves Save image... out of its context menu.
- A `fit:` or `shape:` not known warns, and the default applies. `auth:` beside a `src:` that is
  neither a URI nor an expression warns.
- Without a way to draw a published image, the backend shows its name as text.

**Guide:** §5.11, §5.13, §5.29.

#### `button:`

**Schema:** `$defs/w_button`.

A button: a click queues `on:`.

- `icon:` is a picture drawn in place of the label: a URI (fetched as an `image:`'s, with `auth:`),
  a published image's name, or an expression giving either. It is one line of text tall, or
  `icon_size:` px. Until it loads, when it fails, when it is empty, and where the backend draws no
  pictures on buttons, the label shows.
- `selected:` is `true`, `false` or an expression. While it holds, the button is drawn pressed in;
  `false` marks a button of such a row that is never the chosen one. It is a look only.
- `color:` tints the label (§10.2).
- `default:` is a flag: the button is its form's default. Enter in a one-line text field
  (`input_text:`, `input_int:`) of the innermost group or window around the field that holds a
  default button presses that button, as a click would, after the field's text is committed. A
  group without one passes the Enter out; a window, a mount and the root stop it, and an Enter no
  default takes only commits the field. A disabled default takes the Enter and does nothing. A
  `message_input:` keeps its own Enter.
- No `on:` warns. An `icon:` with no label warns. A `selected:` that is none of its forms warns.

**Guide:** §5.10, §5.27.

#### `separator:`

**Schema:** `$defs/w_separator`.

A rule between the widgets before and after it, in a body or in a menu. Its value means nothing.

**Guide:** §5.3.

#### `app_menus:`

**Schema:** `$defs/w_app_menus`.

In the menu that holds the applications (`app_menus:` a title, §8.4): their menus here, each a
submenu, except those an `app_menu:` above it has placed. Elsewhere it draws nothing. **Guide:**
§5.25.

#### `app_menu:`

**Schema:** `$defs/w_app_menu`.

One application in the menu that holds the applications: `app:` its mount id (a state key or an
expression). While it runs it is that application's menu, titled by the label; otherwise it is an
item, as a `menu_item:` action is, with its `icon:` and `on:` (the shell opens it). An `app_menus`
entry after it leaves that application out. **Guide:** §5.25.

#### `windows_menu:`

**Schema:** `$defs/w_windows_menu`.

The built-in Windows menu (§8.4, `windows_menu:`), placed. In a menu bar, or in a menu of one, it
draws the Windows menu there, as a menu titled by its label (else the menu's own title), and the
menu is not drawn again at the bar's end. Elsewhere it draws nothing. Its label, when it has one,
renames the document's Windows menu. A value of `false`, `no` or `off` turns the document's Windows
menu off. In a mounted document it is ignored: that document's windows are in the outer one's
menu.

**Guide:** §5.9.

#### `spinner:`

**Schema:** `$defs/w_spinner`.

An activity indicator. The host turns it by its own frame clock, not by state, so it turns while
the document's programs wait.

- Its text is its label, or the value at `bind:` (a key or an expression) when it has one. A bare
  `spinner` has none.
- `glyphs:` is `braille` (the default) or `ascii` (`| / - \`); another value warns and is
  `braille`. A surface without braille turns the ASCII glyphs.
- Disabled, it stands still.

**Guide:** §4.

#### `video:`

**Schema:** `$defs/w_video`.

A video player for the URI at `src:` (or an expression giving one).

- `controls:` (default true) draws Play / Pause, a seek slider, Mute and Loop, with the backend's
  own widgets. With `controls: false` it is a decorative picture, and `autoplay:`, `loop:` and
  `muted:` default to true; otherwise they default to false.
- `poster:` is a picture shown until the first frame. `size:` (480 by 270 by default), `fit:`,
  `shape:` and `max_height:` are `image:`'s, applied to its frames. `auth:` and `status:` are
  `image:`'s.
- **Its state** is under `bind:`, else under a key the reader makes at
  `ariadne.media.players.p<n>`: `state` (`idle`, `loading`, `ready`, `playing`, `paused`,
  `ended`, `failed`, `remote` or `unsupported`), `playing` (`1`/`0`; a write plays or pauses),
  `position` and `duration` (seconds), `seek` (a write seeks there; the reader empties it), `muted`
  and `loop` (`1`/`0`; a write changes them), `error`, and `fullscreen` (`1`/`0`; a write opens or
  closes the full-screen view).
- `autoplay: true` starts it once it can, and from then on, until the user presses Play or Pause,
  it plays while its picture shows.
- `fullscreen: true` adds a Full screen button. `badge:` is `image:`'s. `save: false` leaves Save
  video... out of its context menu.
- A player whose widget a frame did not draw is paused, and closed a few seconds later.
- A host with no player sets its state to `unsupported` and offers to open the URI elsewhere.
- No `src:` warns. A `fit:` or `shape:` not known warns, and the default applies.

**Guide:** §5.13.

#### `audio:`

**Schema:** `$defs/w_audio`.

A `video:` with no picture: the same keys, controls and state, 320 px wide by default.
`fullscreen:` and `badge:` are for a picture: each warns here.

**Guide:** §5.13.

#### `text_view:`

**Schema:** `$defs/w_text_view`.

A read-only, scrollable text buffer: the text at `bind:` (a key or an expression), in lines split
at `\n`. The backend keeps its scroll position under the bound key, so a view that comes back keeps
its place.

- `height:` is px; 0 (the default) is the rest of the window. A height below 0 warns and is 0.
- `follow:` (default true) keeps the view at the bottom while lines arrive, if it is there.
  `wrap:` (default true) wraps long lines.
- `on_top:` runs when the view reaches its top, once each time it gets there.
- A missing `bind:` warns.
- Without a view of its own, the backend shows the last lines that fit as text.

**Guide:** §5.15.

#### `message_input:`

**Schema:** `$defs/w_message_input`.

A field to post a message from.

- **Enter sends it:** the reader queues `on:` with `event.text` the message, and writes the empty
  string to `bind:`. A message that is empty or only blanks is not sent. The field keeps the focus.
- Losing the focus keeps the draft at `bind:`. A draft a program writes there shows while the
  field is not being edited.
- `multiline:` (default true) lets the user add a line (Shift+Enter; a terminal may need Alt+Enter
  or Ctrl+J). `max_lines:` (4) is how tall it grows before it scrolls. `max_length:` caps it in
  bytes (0, the default: no cap). `hint:` shows while it is empty. `send:` labels a button that
  sends it, where the backend draws one.
- `live: true` writes the draft to `bind:` at every change. `on_change:` implies `live`, and runs
  each time the draft changes with `event.text` the draft; changes between two drains run it once,
  with the draft as it is then. After a send it runs with `""`.
- A bare-name `on:` gets no `event`.
- No `bind:` warns. No `on:` warns. `max_lines:` below 1 warns and is 4; `max_length:` below 0
  warns and is no cap.

**Guide:** §5.15.

#### `tray_icon:`

**Schema:** `$defs/w_tray_icon`.

An icon at the menu bar's right end. It is drawn only as a child of a `menubar:`; elsewhere it
draws nothing.

- Its label is a named icon (`warning`, `error`, `info`, `check`, `gear`, `mail`, `sync`,
  `user`, `network`, `star`, `clock`, `menu`, `bell`) or any text, drawn as written. A surface
  without the named glyphs draws each name's ASCII stand-in.
- `badge:`, text or an expression, is drawn over its corner; `""` and `"0"` show none. `tone:`
  (`info`, the default; `warn`; `error`; or an expression giving one) colours the badge.
- `icon:` is a picture in place of the glyph: a URI (with `auth:`), a published image's name or an
  expression giving either. The glyph shows until it loads, if it fails, and in a terminal.
- A click queues `on:`. An icon with `items:` opens them as a menu instead.
- When the bar is too narrow, after its menus fold, the icons nearest the menus go into one
  overflow icon at the tray's left end, which lists them as a menu.
- The scalar `clock` and `bell` are the tray's clock and its bell for the host's notifications. In
  a menu bar they are placed there, among the icons; elsewhere they turn the clock or the bell on
  (§8.4, `clock:` and `notifications:`).

**Guide:** §5.22, §5.24.

#### `tabs:`

**Schema:** `$defs/w_tabs`.

A tab bar bound to a key.

- **Over `children:`**, each child is a tab, titled by its `tab:`, else its `label:`, else its
  `title:`, else its own label, else `Tab <n>` (from 1). Only the selected child is drawn, under the
  bar.
- **Over `options:` alone** (with `values:`, as `combo:` takes them) it is a bar and nothing more.
- The key, `bind:` or else `tree.<id>.tab` (`<id>` its `id:`, else one made from its label), holds
  the selected tab's title or value. `default:`, else `def:`, else the first seeds an unset key. A
  write to the key from anywhere selects that tab. A pick writes the key, then queues `on:`.
- Neither `children:` nor `options:` warns. `values:` and `options:` of different lengths warn,
  and the values are ignored.
- A backend without tabs draws a row of radio buttons.

**Guide:** §5.3.

#### `list:`

**Schema:** `$defs/w_list`.

The rows of a state array, one selected, with Add and Remove. The row count is at `bind:` and row
`i`'s fields at `<bind>.<i>.<field>`. Each row shows its `field:` (`name` by default).

- The selection is the row's index at `current:` (default `<bind>.current`), `-1` for none. A click
  on another row writes its index, then queues `on:`.
- `add: true` adds an Add button. It appends a row with the fields `new_item:` gives (`{n}` in a
  value is the row's number, from 1; without `new_item:` its `field:` holds the number), writes the
  count, selects the row, then queues `on_add:`.
- `remove: true` adds a Remove button. It deletes the selected row, moving each row after it up
  (its whole subtree), writes the count and the selection, then queues `on_remove:`.
- `rows:` is how many rows show at once (6, at least 1). A count that is not a number is 0; the
  count is at most 100000.
- No `bind:` warns. A `new_item:` that is not a map warns and is ignored.
- A backend without a list draws its rows as stacked radio buttons with the two buttons under
  them.

**Guide:** §5.3.

#### `heatmap:`

**Schema:** `$defs/w_heatmap`.

A grid of cells from the subtree at `bind:`, each filled by its value from a colour ramp.

- **The subtree** holds `rows`, `cols`, and `cells.<r>.<c>` with `v` (the value), `text`, `mark`
  (truthy: a corner triangle in `mark_color:`, white by default) and `tip`. A cell with no children
  is its value alone. A cell with no value is drawn empty. `row_labels` and `col_labels` are
  children or comma-separated text. A side past 256 cells draws its first 256, and warns.
- **`ramp:`** is a list of `[value, colour]` stops, sorted by value. Between two stops the colour
  is mixed in proportion; past the ends it is the end stop's. With no ramp every value is one grey.
  The reader colours the cells, so every backend shows the same colours.
- `cell_size:` (28) and `gap:` (2) are px. `labels:` is a flag, `none`, or `{rows, cols}`
  (default: both drawn). `legend:` is `none` (the default), `bottom` or `right`; true means
  `bottom`.
- **Its `tooltip:`** is the hovered cell's, with `{row}`, `{col}`, `{v}`, `{text}`,
  `{row_label}`, `{col_label}` and `{mark}` filled in, and computed on the read lane when it is
  then an expression. Without one, a cell's `tip` is its tooltip.
- **Its `on_click:` and `on_hover:`** run per cell, with the cell as `event`: `row` and `col`, `v`
  (nil with no value), `text`, `row_label`, `col_label` and `mark`.
- **`pick:`**: a click on a cell writes `<pick>.row`, `<pick>.col`, then `"row,col"` to `<pick>`,
  then queues `on:` with the cell as `event`. The cell `<pick>` names is outlined.
- No `bind:` warns. `on:` without `pick:` warns: it never runs. A ramp stop that is not
  `[value, colour]`, a `cell_size:` not above 0, a `gap:` below 0, a `legend:` not known and a bad
  `mark_color:` each warn, and the default applies.
- The core lays the heatmap out and draws it on the canvas's primitives (Backend::canvas): in px
  where the backend has pixels, on whole cells in a terminal, where the canvas takes the
  keyboard's focus with a `pick:` or an `on_click:` (the arrows move a cell, Enter or Space clicks
  it). A backend that draws no picture shows the label, a line of column labels, then a line per
  row with each cell's text (else its value), `*` after a marked cell and `.` for no value, then
  the legend's stops.

**Guide:** §4.

#### `canvas:`

**Schema:** `$defs/w_canvas`.

A drawing of the shapes in the subtree at `bind:`, in a box of its own, with the pointer reported
in the drawing's own units and the shape under it.

- **The shapes** are the children of `<bind>.shapes`, one each, named; a shape's fields are its
  leaves. `kind` is `rect` (`x`, `y`, `w`, `h`, `r`), `circle` (`cx`, `cy`, `r`), `ellipse`
  (`cx`, `cy`, `rx`, `ry`), `line` (`x1`, `y1`, `x2`, `y2`), `polyline` or `polygon` (`points`,
  comma-separated x, y pairs), `path` (`d`, SVG path data), `text`, `image`, `sprites` or `group`.
  A shape belongs to the group its `parent` names.
- **A text** (`x`, `y`, `size` in px, `anchor` `start`, `middle` or `end`, `baseline` `top`,
  `middle` or `bottom`) is `text`, or `runs`: a list whose elements are a value or a dict of
  `text`, `style`, `href`, `tooltip`, `color` and `size`, as a `text:`'s runs (§5.20). `wrap` (px)
  breaks its lines, at most `max_lines` (the last ends in an ellipsis), placed by `align`
  (`start`, `middle`, `end`) with lines `line_height` (1.2 by default) times their largest size
  apart. It is drawn at its size in px, turned with its `rotate` and its groups'.
- **A picture** (`image`: `x`, `y`, `w`, `h`, `src` and `auth` as `image:`'s, `fit` `contain`,
  `cover` or `fill`) draws the part of the picture `clip` (`x, y, w, h` in its px) names, or the
  cell `frame` (from 0, row by row, wrapping) of a `sheet` (`cols, rows`), sampled `nearest` or
  `linear` (`sampling`). **A sprites batch** (`sprites`: `w`, `h`, `src`, `clip`, `sheet`,
  `sampling`) draws that picture once for each point of `at` (`x, y, x, y, ...`), centred there,
  with its own `frames`, `angles` (degrees), `scales` and `alphas`; a list shorter than `at`
  repeats its last entry. A batch is moved by one write to `at`.
- **Every shape** takes `fill` (a colour, `none`, or `linear-gradient(<angle>deg, <colour>
  [<at>%], ...)` with two to 16 colours over its bounding box), `stroke`, `width` (canvas units,
  `0` a hairline), `dash`, `cap`, `join`, `rule` (`nonzero`, `evenodd`), `opacity`, `z`,
  `visible`, `hit` (`auto`, `box`, `none`; on a group also `whole`), `tip`, and a transform:
  `matrix`, then `scale` and `rotate` (degrees) about `origin`, then `translate`. A group's
  transform, `opacity`, `visible` and `hit: none` apply to its members. A colour is one of
  §10.2's forms, or `#rrggbbaa`, or `r,g,b,a`. A closed shape with neither `fill` nor `stroke`
  is filled, and an open one with no `stroke` stroked, in the text colour. A leaf the reader
  does not know is the document's own, and is ignored without a warning. A list leaf (`runs`,
  `points`, `at`, `frames`, `angles`, `scales`, `alphas`) is a value, or a list's elements
  (`<leaf>.0`, `<leaf>.1`, ...) up to the first missing one, as `state-set-tree` writes it.
- **Order.** Top-level shapes by `z`, then by name (a whole number as a number, first), each
  group's members after the group's place, sorted the same way. A `parent` that names no group,
  a loop, or a chain deeper than 16 leaves the shape out.
- **Units.** `view:` (`[x, y, w, h]`, or a key or an expression read each frame giving
  `"x,y,w,h"`; the box in px by default) is what the box shows, mapped by `fit:` (`contain`, the
  default; `cover`; `fill`); `y_up: true` makes y grow upward.
- **`size:`** is `[W, H]` px or a width (the height then follows `view:`'s shape; `[320, 240]`
  by default); `fill:` (`true`, or a share, `"N%"` or 0 to 1) makes it fill its window's room as a
  viewport's does. `background:` (§10.2) draws behind the shapes.
- **It reads** the subtree again only where it was written since the last frame it was drawn,
  and every frame the shapes that follow a link. It keeps no copy of the shapes beyond the
  geometry it draws, and writes nothing under `bind:`.
- **The pointer.** Its handlers' `event` adds `cx` and `cy` (the pointer in canvas units),
  `dcx` and `dcy` (the drag), `shape` (the topmost shape under the pointer, by its fill, its
  stroke within half its width or 3 px, whichever is more, a text's box, a picture's quad or a
  batch's instance, named as the outermost group around it with `hit: whole` when there is one;
  for a drag the shape it began on, for the whole gesture; `""` for none), `lx` and `ly` (in that
  shape's own units), `parents` (its groups, innermost first), `index` (the batch's instance,
  the last drawn first; -1 for none), and `link` and `href` (a text's link under the pointer, by
  its runs' order; -1 and `""` for none). `on_drag_start:`, `on_drag:` and `on_drag_end:` are the
  press, the move and the release. `pick:` on a click writes `<pick>.x`, `<pick>.y`,
  `<pick>.index` and `<pick>.href`, then the shape's name (`""` off every shape) to `<pick>`,
  then queues `on:`; without `pick:`, `on:` never runs. `pointer:` keeps `<pointer>` (the shape),
  `.x`, `.y` and `.index` while the pointer is over it, written only when they change, and
  empties them when it leaves. Its `tooltip:` fills in `{shape}`, `{cx}`, `{cy}` and `{tip}`;
  without one, the hovered shape's `tip` (else its group's, else a link's tooltip) is the
  tooltip. Its `context_menu:` opens with `on` `canvas`, and `shape`, `cx` and `cy` where it was
  opened.
- `status:` names a key kept `loading`, `ready` or `failed` for its pictures, with the reason
  at `<key>.error`.
- **Limits.** 4096 shapes, 16384 points or path commands a shape, 262144 vertices after
  flattening, 1024 bytes a text and 4096 runs, 16384 instances a batch, 64 pictures, numbers
  finite and at most 10⁹ in size; past one, the rest is left out, and the reader warns once.
- No `bind:` warns, and the widget draws a line saying so. A `fit:`, `terminal:`, `size:`,
  `fill:` or `view:` not known warns, and the default applies. A leaf that does not parse warns
  once and takes its default; a geometry leaf that does not parse leaves its shape out.
- `terminal:` is `picture` (the default) or `text`. The terminal backends draw `picture` as
  the core's raster of it: half-blocks, or the terminal's pixels (kitty, Sixel, iTerm), its
  texts as cells, a column 8 px and a row as many px as keep a px square; a cell nothing was
  drawn in shows what is under the canvas, and a press is hit at its cell's middle. With `text`,
  on a terminal without colour, or on a backend without a canvas of its own, the backend draws
  the text form: the label, `canvas WxH, N shapes`, then a line per shape with a `tip` or a
  `text`, at most 32, then `... and N more`; with a handler, `pick:` or `pointer:`, each line is a
  button that picks its shape.

**Guide:** §5.33.

#### `table:`

**Schema:** `$defs/w_table`.

One grid: a header row of `columns:` over `rows:` rows of `cells:`.

- **Columns:** each is a label, or `{label, width, sort}`. `width:` is an extent, as a
  `col_widths:` entry takes. `sort:` is the key a click on the header sorts by; a column without
  one does not sort.
- **Columns from state:** `columns: {bind: <key>}` reads the columns each frame. Column `j` is
  the node at `<key>.<j>`, for `j` = 0, 1, ... while it exists (at most 1024): its `label`,
  `width` and `sort` children are a column's keys, read as the document's are; with no `label`
  child, its own value is its label. With no `<key>.0` the table draws nothing, and does not warn.
- **Rows:** `rows:` is a count, as `repeat:` takes one. `cells:` has one widget per column, the
  template of every row, `{i}` the row from 0; each row is drawn under its own identity. A cell
  that `visible_when:` hides is drawn empty and keeps its place.
- **Cells from state:** `cells: {bind: <key>}` draws row `i`, column `j` as the text at
  `<key>.<i>.<j>`, as a `text: ""` with that `bind:`; a missing one draws empty.
- **Another set of columns** from state (another count, a label or a width) is drawn as a grid
  the backend has not drawn before, so none of the widths it kept for the set before are applied.
  The labels the persisted widths (`tree.<id>.columns`) were drawn for are kept at
  `tree.<id>.column_labels`, one a line; when they are not the columns', the widths are dropped,
  the columns start at their own `width:`, and they persist from there. A change of `sort:` alone
  keeps the grid. A static table writes no `column_labels`.
- **One from state, the other a list** warns, and draws what it can: under columns from state, a
  `cells:` list draws column `j` with its cell `j`, and a column past its end empty; under a
  `columns:` list, `cells: {bind}` draws those columns with each row's cells from state. A
  `{bind}` that is no state key (none, or an expression) warns, and is none.
- **The sort** is text at `bind:`, else at `tree.<id>.sort`: `""` for none, `name` for ascending,
  `-name` for descending. A click on a sortable header makes it that column descending when it was
  that column ascending, and ascending otherwise; it writes the key, then queues `on:`. A write
  from anywhere else changes the header's arrow and runs no `on:`. The reader does not sort rows:
  the document does, in `on:`.
- `resizable:` (default true) lets the user drag the column seams; the widths persist at
  `tree.<id>.columns`, as a resizable grid's (`group:`). `borders:` is a layout's.
- `fill: true` makes the table take the rest of its window. Across, its px columns are their
  widths at the least and share the width past them in proportion to those widths (unless the
  table has `"N%"` columns, which take the spare width as they do anyway). Down, in a window with a
  height of its own, its rows' area runs down to what the window draws after it. The reader
  writes how many rows fit there to `tree.<id>.fit` (an int; 0 in a window that fits its content,
  which has no room past the table's), so a document can page by it. In a window that fits its
  content the table is drawn as without `fill:`.
- `<id>` is its `id:`, else its label, else one made from its place in the tree.
- Its own `on_click:`, `on_hover:` and `tooltip:` do nothing: they belong on its cells.
- **Selection:** `select:` is `none` (the default), `single` or `multi` (`multiple` the same; a
  flag is `single` or `none`); a `selection:` key alone makes it `single`. The selection is text
  at `selection:`, else at `tree.<id>.selected`: the selected row's key, or with `multi` each
  selected row's key on a line of its own, `""` for none. A row's key is its `row_key:` (a state
  path or an expression, `{i}` the row, read as a cell's `bind:` is), else its index. A click on
  a row (not on a widget in a cell that takes clicks) selects it alone; with `multi`, Ctrl toggles
  it and Shift takes the rows from the last row clicked to it (Ctrl and Shift: added); with
  `single`, Ctrl on the selected row clears it. A change writes the key, then queues `on_select:`.
  A write from anywhere else changes which rows are drawn selected and runs no `on_select:`.
- **Activation:** a double-click on a row, or Enter while it has the focus, queues `on_activate:`.
- **Its menu:** a `context_menu:` (§5.30) is over the whole table, and asked for on a row it first
  selects that row when it is not selected. Its `event` has `on: table`.
- `on_select:`, `on_activate:` and the menu's items get the row as `event`: `row` (its index, an
  integer; `-1` for none) and `key`. The menu's is the row it was asked for on, else the first
  selected row, else none.
- A terminal draws a selected row inverted and the row with the focus marked; Up and Down move
  the focus and the selection a row (Shift extends it).
- The outer `{i}` of a `repeat:` reaches `selection:`, `on_select:`, `on_activate:` and the keys
  of `columns: {bind}` and `cells: {bind}`, not `row_key:`, whose `{i}` is the row.
- No `columns:` warns, and it draws nothing. No `rows:` warns, and it draws its header alone.
  Fewer cells than columns warn, and the rest of each row is empty. More warn, and the extra cells
  are dropped. Columns from state with no `cells:` warn, and their rows are empty. A cell's `repeat:` warns and is ignored. A `select:` that is not one of its values
  warns and is ignored; `on_select:` with `select: none` warns (it never runs), and so does a
  `row_key:` with no selection.

**Guide:** §5.3, §7.1.

#### `tree:`

**Schema:** `$defs/w_tree`.

The children of a state key as nodes, each opening onto its own children.

- **The root** is `bind:`, a state key (`/` is the app's root). Its children are the top nodes,
  and each node's children are its own, in name order, as `repeat: {children: key}` enumerates
  them. A node's key is its path under the root (`volumes.head`). `field:` names a child whose
  value a node shows (that child is no node of the tree), else the node shows its name.
- **Lazy:** only an open node's children are listed; a closed one's are only counted, to know
  whether it opens. The open nodes' keys are kept at `tree.<id>.expanded`, one a line. Opening a
  node writes it there, then queues `on_expand:`, before the next frame lists its children, so a
  document may fill them in (a node waiting to be filled shows a child, say `loading`, until it
  is). `depth:` limits how many levels show (0, the default: all).
- **Selection:** `select:` is `single` (the default), `multi` or `none`, as a table's; the
  selection is at `selection:`, else `tree.<id>.selected`, the selected nodes' keys one a line. A
  click on a node's text selects it as a table's click selects a row (Shift's range is the nodes
  shown between); a click on a branch's mark opens or closes it. A change writes the key, then
  queues `on_select:`.
- **Activation:** a double-click on a node, or Enter while it has the focus, queues
  `on_activate:`.
- **Its menu:** a `context_menu:` is over the whole tree, and asked for on a node it first
  selects that node when it is not selected. Its `event` has `on: tree`.
- `on_expand:`, `on_select:`, `on_activate:` and the menu's items get the node as `event`: `key`,
  `path` (its state path as the document names it, the bind and the key, which `state-get`
  takes), `name` (the key's last part) and `depth` (0 for a child of the root, an integer; `-1`
  for none). The menu's is the node it was asked for on, else the first selected node, else none.
- `rows:` makes it a scrolling box that many lines tall where the backend scrolls (0, the
  default: as tall as it is). `empty:` is shown while the root has no children.
- A terminal: Up and Down move the focus and the selection, Right opens a node or goes to its
  first child, Left closes it or goes to its parent, Space selects (Ctrl: toggles), Enter
  activates. A backend without a tree draws each node as a button, a click selecting it and on a
  branch already selected opening or closing it.
- At most 10000 nodes show; past that a warning says so.
- No `bind:` warns, and it shows nothing. A `depth:` or `rows:` below 0 warns and is ignored.

**Guide:** §5.3.

#### `app_settings:`

**Schema:** `$defs/w_app_settings`.

Where the settings pages that running documents add are drawn (§8.4, `contributes:`). Its label,
or its `section:`, is `applications` (the default) or `main_window`; another value warns and is
`applications`.

- It draws each page of its section, under a heading of the application's name and the page's
  title: the document's own pages, then those of each running mount that holds `extend.settings`,
  in the order they opened.
- Each page's widgets are bound and run in the scope, and with the functions, of the document that
  added it.
- In the `main_window` section only the application in the main view (`front:`) shows its pages,
  and the document's own show only while no application is there.

**Guide:** §5.31.

#### `message_box:`

**Schema:** `$defs/w_message_box`.

A message box the Runtime shows over the document, modal, while the key `show:` is true. Its
label is the message (an expression is read when the box opens). It draws nothing of its own.

- `title:` is its title; without one, its `kind:` names it (`Message`, `Warning`, `Error`,
  `Question`). `kind:` is `info` (the default), `warning`, `error` or `question`; another value
  warns and is `info`.
- `buttons:` are its buttons, left to right, a list or one comma-separated text; without them, OK.
- `input:` is a key a text field under the message edits as the user types; Enter in it presses the
  first button. `password: true` masks it.
- An answer writes the button's label, or `""` for the box's close button, to `bind:`, writes `0`
  to `show:`, then queues `on:` in the widget's scope. `show:` turning false first closes the box
  with no answer and runs nothing.
- One box per instance; a box opened over another dialog is over it, which is drawn disabled until
  it is answered.
- A missing `show:` warns: the box never opens.

**Guide:** §5.32.

#### `file_dialog:`

**Schema:** `$defs/w_file_dialog`.

The Runtime's file dialog, shown over the document, modal, while the key `show:` is true. Its label
is its title. It draws nothing of its own.

- It lists the files within the document's file access: for a local document the disk, from
  `dir:`; for a sandboxed one its own files, which it cannot leave. In a browser page it lists the
  page's private files (OPFS), with a button for the page's file picker, whose file is kept among
  them. `accept:` is what it takes: `.ext`, `type/subtype` and `type/*`, a list or one
  comma-separated text.
- A pick writes the file's handle (`file:N`, never a path) to `bind:`, or `""` when cancelled,
  writes `0` to `show:`, then queues `on:` in the widget's scope. `(file-info H)` reads the file's
  name and size, and `(data-open NAME H)` reads it into a dataset.
- `show:` turning false first closes it with no answer and runs nothing. A sandboxed document with
  no files of its own gets a warning and the answer `""`.
- A missing `show:` warns: the dialog never opens.

**Guide:** §5.32, §10.8.

#### `color:`

**Schema:** `$defs/w_color`.

An RGB picker bound to a key holding `"r,g,b"`, each 0 to 1.

- `default:`, else `def:`, seeds an unset key; without either, `1,1,1`. A value that does not
  parse shows white.
- `fmt:` is `rgb` (a field per channel, the default) or `hex` (one `#rrggbb` field beside the
  swatch); another value warns and is `rgb`. A backend without the hex form draws the `rgb` one.
- A committed edit writes `"r,g,b"`, then queues `on:`.
- A missing `bind:` warns.
- Without a picker, the backend shows `label: r,g,b` as text.

**Guide:** §5.26.

### 10.4 Custom widget types

**Schema:** `$defs/custom_widget`, `$defs/w_custom`.

A map with `type:` naming no built-in type, and holding no built-in type key (§10.1), is a widget
of a custom type. Its handler is the host's.

- **Props.** Every key the loader does not read itself is the widget's props, kept as a tree of
  values for its handler. The keys a reader reads itself are `type`, `title`, `label`, `widget`,
  `bind`, `on`, `children`, `items`, `id`, `visible_when`, `enabled_when`, `disabled_when`,
  `tooltip`, `repeat`, `autofocus`, `hover`, `context_menu` and the pointer handlers, with §10.2's
  meaning.
- **`bind:`** resolves as any widget's. A reader reads the key's value as text and hands it to the
  handler; when the handler reports a committed edit, the reader writes it there. `on:` is the
  handler's to fire: a reader does not queue it by itself. Events the handler reports are queued
  with their fields, as `on:` is.
- **Children** are drawn only where the handler draws them.
- **Dispatch.** A reader draws the widget with the handler registered for its type: one composed of
  built-in widgets, which draws on every backend (`register_widget_type`), else one the backend
  draws itself (`custom_widget`). With neither it draws a placeholder, the text `[<type>?]`, and
  the load warns that the type has no handler. A document declares the types it needs in
  `customs:` (§8.1), and a required type the reader lacks refuses the load.
- **Schema.** The schema checks the keys of the types libcvc bundles, below, and of those a host
  registered an entry for (`register_custom_schema`, guide §14.5). Any other custom type's keys
  are open: only the shared keys are checked.

The types below are libcvc's. Each draws only on a host that registers it; elsewhere it is a
placeholder.

#### `type: viewport`

**Schema:** `$defs/w_viewport`.

A view of a scene inside a window: the document's `scene:`, one of its `scenes:` (`scene: <id>`),
or a mounted document's (`scene: {mount: <as>}`). cvcGL's GL hosts register it
(`src/cvcGL/ariadne/scene_views.cpp`).

- Its name is `view:`, else its `id:`, else `view`. Its camera is at
  `<prefix>.viewers.<view>.camera`, under the scene's own prefix wherever the widget stands. A
  `camera:` naming one of the scene's cameras, or `main`, draws from that camera instead.
- It draws the untagged nodes and those with a tag in `show:` (every tag when unset), less those
  with a tag in `hide:`. `bind:` names a key whose value is the tags to show, read each frame, in
  place of `show:`. `override:` restyles nodes in this view only, in order. How many nodes its
  entries reach, one for each entry and node it names (`"*"` not counted), is at
  `<prefix>.viewers.<view>.override_nodes`, written when it changes.
- `input:` true (the default) lets a drag turn the camera; `false` ignores the pointer; `pick`
  makes the left button pick. A pick writes its fields under `pick:` (default
  `viewers.<view>.pick`), resolved as `bind:` is, then runs `on_pick:` with them in `event`.
  `pointer:` names a key the view writes a hover pick under.
- Its right-click menu's `event` carries the pick at the click (§10.2, `context_menu:`).
- Its size: `width:` in logical px (unset or 0: the room across) by `height:` (unset or 0: 3/4 of
  the width). `fill: true` makes it the room across by the room left below it in its window; a
  share, `"N%"` or a number between 0 and 1, makes it the room across by that share of the room
  below, so views stacked in a window share its height. In a grid's cell the room below is still
  the window's, less the cell's padding. In a window that fits its content (no `size:`, not
  resized by the user) a filling view is its width by its height.
- A scene the host has not realized draws a line of text saying so.

**Guide:** §5.18.

#### `type: stream_view`

**Schema:** `$defs/w_stream_view`.

The newest frame of a live video stream, drawn as an image. Its stream is the value at `bind:`
when not empty, else `stream:`; with neither it draws nothing. The reader publishes each new frame
as the image of the stream's name and draws that image, so a still image the host published under
the name shows when the stream is not live. With no image it draws a line of text saying so.
`size:` is a width in px (the height follows each frame), or `[w, h]`, a box each frame is fitted
inside with its shape kept; missing, malformed or not positive, it is a 256 px width. cvcGL's
ImGui hosts register it (arigl), and so do `ari` and `arigl --terminal` for the terminal
(`src/cvcGL/ariadne/stream_view_widget.cpp`, `src/cvc/ariadne/stream/stream_view.cpp`).

In cvcGL's ImGui hosts, `link:` names a relay link the document holds, as a media verb's `link`
does (§11.7, *Media and GL streams*), and `peer:` a participant's pid on it. With `link:` the
stream is that participant's camera, the token at `media.<peer>.camera` under the link's state;
`bind:` and `stream:` are not read. A link the document does not hold, no `peer:`, or no camera
for the participant draws a line of text saying so. Drawn at all, the widget has the link take in
media. Once no new frame has come for 2 s, the last one draws dimmed, marked `paused`. The
terminal's `stream_view` does not read `link:` or `peer:`.

**Guide:** §4, §9.8.11.

#### `type: status_dot`

**Schema:** `$defs/w_status_dot`.

A small filled circle whose colour comes from state, a status light beside a name. The value at
`bind:` is `"COLOUR"` or `"COLOUR TOOLTIP..."`: `green`, `red`, `black`, `amber`, `grey`, or
`"r,g,b"` in 0 to 1. The words after the colour are its tooltip. An empty value, or one that names
no colour, draws no dot and keeps its space. `size:` is the diameter in px, above 0 and at most 64;
otherwise 10. cvcGL's ImGui hosts register it (`src/cvcGL/ariadne/status_dot_widget.cpp`).

**Guide:** §4.

#### `type: labeled`

**Schema:** `$defs/w_labeled`.

A caption (its label: `title:`, else `label:`) and, under it, the value at `bind:`, read-only. It
is composed of `text:` widgets, so it draws on every backend of a host that registers it (arigl,
in a window or a terminal; `src/cvcGL/ariadne/bundles.cpp`).

**Guide:** §4.

#### `type: scene_menu`

**Schema:** `$defs/w_scene_menu`.

The Scene menu's items, placed as a child of a `menu:`, into which it draws them: toggles for the
shadows and the grid, axes and bounds, and ticks that open the `scene_panel` and, when the host
has a stage lighting rig, the `stage_lighting_panel`. cvcGL's hosts with a scene register it
(`src/cvcGL/ariadne/scene_panels.cpp`).

**Guide:** §4.

#### `type: scene_settings`

**Schema:** `$defs/w_scene_settings`.

The Scene menu's items without the panel ticks, on the scene the host names as focused, else the
document's (arigl's Settings menu). Registered with `scene_menu`.

**Guide:** §4.

#### `type: scene_panel`

**Schema:** `$defs/w_scene_panel`.

cvcGL's scene panel, in a window of its own, opened by `scene_menu`'s tick. Registered with
`scene_menu`.

**Guide:** §4.

#### `type: stage_lighting_panel`

**Schema:** `$defs/w_stage_lighting_panel`.

The stage lighting rig's panel, in a window of its own, opened by `scene_menu`'s lighting tick. On
a host with no rig it draws nothing. Registered with `scene_menu`.

**Guide:** §4.

### 10.5 Backends

A backend draws the tree and reports the user's edits; the reader owns the tree and the state. A
backend never writes state: it draws the value it is handed and returns the edit, and the reader
writes it (§10.2). libcvc's backends are ImGui (`src/cvcGL/ariadne/ImGuiBackend.cpp`), FTXUI
(`src/cvc/ariadne/ftxui_backend.cpp`) and tvision (`src/cvc/ariadne/tvision_backend.cpp`, whose
window bodies are FTXUI's). The browser pages run the same backends: arigl-web ImGui, `ari.html`
FTXUI.

**What a reader MUST do on every backend:**

- Draw every built-in widget: in the backend's own form, or else in the text form its §10.3 entry
  gives. A backend without a type's own form gets a form made of the widgets it has: a radio as a
  combo, a tab bar as a row of radio buttons, a list as radio buttons and two buttons, a settings
  editor as a flat list of fields, a transfer-function editor of sliders, pickers and buttons, a
  message field as a text field, a canvas as a picture where the backend shows pictures, else as
  its text form.
- Keep every widget's state behaviour the same: what it reads, seeds and writes, when it commits,
  and which handlers it queues. A form made of other widgets writes what the type's own would.
- Not substitute one widget for another on its own. A document that needs something only some
  backends draw says so in `requires:` (§8.1), or asks with `(has? ...)` and chooses itself. A
  capability token that names a feature below holds only where the backend draws it.
- Show a `password: true` field's mask, never its text.
- Never apply an edit, nor fire a handler, of a disabled widget.

**What a reader MAY leave out where a backend cannot draw it,** drawing the widget without it:

- pictures: an image, a background, a button's or a tray icon's or a menu item's picture, a
  picture in a line of text (the label, the glyph, the shortcode or the image's name shows
  instead), and a picture's badge;
- colours, and the look of a chosen button;
- tooltips, and the pointer handlers (a backend that reports no pointer on an item fires none),
  and a group as one item (a group's `on_click:` is then its last widget's);
- right-click menus;
- window chrome: a close button, a maximize button, resizing by an edge, raising a window;
- columns: a grid may flow its cells as a vertical stack;
- the tray's own form (each icon is then a menu at the bar's end) and folding the menu bar;
- a picture's width as a share of its line (the widget's own width is used);
- rich text's styles and links (the runs' text shows on one line);
- the full-screen view of a picture, and a player (the media widget says `unsupported`);
- a scene: a viewport and the other scene widgets are placeholders on a host that draws no scene,
  which warns that it ignores the scene unless the document lists `gl.scene` as optional (§5.1).

A backend without pixels places and sizes in its own units. libcvc's terminal backends convert a
document's px by a nominal cell of 8 by 16 px, and convert reported geometry back, so geometry
persisted under one backend holds under another.

A custom type's handler is a backend's or a host's: where neither has one, the widget is a
placeholder (§10.4).

Beyond these rules a backend's look is its own: the glyphs, spacing and layout it draws a widget
with, a settings editor's rows and columns among them. This file does not specify them, and a
document must not depend on them.

## 11. Built-ins

This section says what a document's programs (§7) can call: the evaluator's special forms, the
core built-ins and the standard library every program has, the verbs on the state tree, on
processes and on messages, and the verbs Ariadne's hosts register. The syntax of a program is
[STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md); this section does not restate it.

Each family has an entry. **Registered** says where libcvc binds it and which hosts have it;
**Lanes** says which lanes of §7.5 have it; **Guide** points at the explanation. Where the guide
is not [ARIADNE.md](ARIADNE.md), the entry names the document.

### 11.1 Values, errors and lanes

**Values.** A program computes with these values. `(type-of x)` returns the name in the first
column.

| `type-of` | Value |
|---|---|
| `"nil"` | nil, the literal `nil`: no value, neither true nor false |
| `"bool"` | true (`true`, `#t`, the symbol `t`) or false (`false`, `#f`) |
| `"int"` | a signed 64-bit integer |
| `"float"` | a double |
| `"string"` | UTF-8 text |
| `"bytes"` | octets |
| `"symbol"` | a name, as `quote` returns it |
| `"list"` | a list; `()` is the empty list |
| `"dict"` | string keys to values, in the order they were added |
| `"closure"` | a function made by `lambda`, `defun` or `defclass` |
| `"native_fn"` | a built-in or a host verb |
| `"generator"` | a lazy sequence (§11.3, *Generators*) |
| `"volume"` | a grid of voxels: a `data:` block's, `state-data-get`'s, or one the program made (`volume.new`, §11.4) |
| `"mesh"` | a mesh: a `data:` block's, `state-data-get`'s, or one a verb made |
| `"data_object"` | any other value a host made: a height field, a molecule, a stream |

- Nil and false are falsy. Every other value is truthy, `0`, `""` and `()` included. Nil is not
  false: `(= #f nil)` and `(is-null #f)` are false.
- The symbols `nil` and `t` always evaluate to nil and true. A program cannot rebind them.
- A list or a dict is held by reference. `append`, `set-nth`, `del-nth`, `set-attr` and
  `del-attr` change it in place, and every holder sees the change. So is a volume, which
  `v[x, y, z] <-`, `volume.set-box` and `volume.fill` change (§11.4). Every other built-in leaves
  its arguments as they were.

**The printed form** of a value is what `print` writes, what `str` gives for anything but a string
(which is itself), and what `state-set` stores for a list or a dict.

- nil is `nil`, the booleans `#t` and `#f`, an int its digits.
- A float is the shortest text that reads back as the same double: `0.1`, `1e+21`, `inf`, `nan`.
- A string is its text between double quotes, with nothing escaped.
- Bytes are `b"…"`: printable ASCII as it is, `"` and `\` escaped, every other octet `\xNN`.
- A symbol is its name. A list is `(a b c)`, a dict `{"k": v, "k2": w}`.
- A function is `<closure>` or `<native_fn>`, a generator `<generator>`.
- A volume is `#<volume 64x64x64 float>`: its dimensions and its voxel type. A mesh is
  `#<mesh 8 points 12 tris>`: its points and each kind of element it has (`lines`, `tris`,
  `quads`, `tets`, `hexes`). Any other host value is `<data_object:TYPE>`. None of these reads
  back as the value.
- Past 64 KiB the text stops, and ends with `…` (U+2026).

**Errors.** A built-in that fails raises an exception (§11.3, *Errors and exceptions*), which a
program can catch with `try`.

- Calling a name bound to nothing is a `NameError`. Calling a value that is not a function is a
  `TypeError`.
- The head of a call MUST be a symbol. `((lambda (x) x) 1)` is a `TypeError`; `apply` calls a
  function value.
- The core built-ins (§11.3) raise `TypeError` for a wrong number of arguments or an argument of
  the wrong type. For the other built-ins this section says "an error" and does not fix the
  class, unless it names one.
- A built-in whose result would be larger than the per-call allocation limit raises
  `MemoryError` before it builds the result. The limit is the smaller of `limits.max_alloc_bytes`
  (16 MiB by default) and what is left of the program's memory budget.
- A budget that runs out (§7.5) is not an exception. It ends the program, and no handler or
  `finally` runs.

**Lanes.** §7.5 runs programs in two lanes.

- **The read lane** has exactly these names: the special forms §7.5 lists, the read-lane
  built-ins below, `has?` (§11.9) and a host's read functions (§11.8).
- **The action lane** has every name in this section that its host registered, with one
  exception: `init:` (and a fragment's `init:`) lacks the runtime's own verbs, which need a
  running document (§11.7: *Applications*, *Notifications*, *Window and clipboard*, *Files*). In
  `init:` an async verb runs in place and blocks until it is done, and `with-lock` never waits: a
  busy lock is as `:timeout 0`.
- A host MAY run a document in a sandbox (the shell's principals: a `file:` or `remote:`
  document). A sandboxed program has the core built-ins, the standard library, the state verbs,
  the sandbox-safe verbs (§11.7) and the verbs its shell entry grants by name in `verbs:`. Any
  other host verb raises `PermissionError`, and `has?` answers false for it.
- A sandboxed document reads a file only in one of **the sandbox's formats**, known by the
  extension of the file's name, in any case: an Ariadne document (`.ari`, `.aria`), a PNG or JPEG
  picture (`.png`, `.jpg`, `.jpeg`), a model that names no other file (`.glb`, `.off`, `.ply`,
  `.stl`), a volume (`.rawiv`, `.mrc`), contours (`.contour`, `.ser`, `.cvcc`), VolumeGridRover
  point classes (`.vgr`), JSON (`.json`), a molecule (`.pdb`, `.cif`, `.mmcif`) or an MP4 video
  (`.mp4`). A file in a `cvcpkg://` package (§9.3) is not checked, since the registry's SHA-256
  checks the package, and a built-in mesh (a name ending in `.bunny`) reads no file.
  - A file of another format, or whose name has no extension, is refused, naming why: one a
    scene or a `data:` entry names refuses the mount (§4.4), and one a verb names is a
    `PermissionError` (§11.7, *Data*).
  - A dataset's `as:`, when given, is one its format is read as: `bytes` for a picture, a molecule
    or a video, `mesh` for a model, `volume`, `contours` or `point_classes` for those formats, and
    `json` or `heightfield` for JSON. Another is refused.
  - A dataset that arrives as an archive is refused, unless it is a `cvcpkg://` package, and each
    file it arrives as is checked by its name.
  - A picture or a video a widget shows is checked by its bytes as well: anything but a PNG or
    JPEG picture or an MP4 video, by its signature, is refused. Its name may have no extension.

**The read-lane built-ins** are `+`, `-`, `*`, `/`, `%`, `<`, `>`, `<=`, `>=`, `=`, `!=`, `int`,
`float`, `str`, `is-int`, `is-float`, `is-string`, `is-null`, `is-list`, `type-of`, `not`, `and`,
`or`, C's `==`, `&&` and `||`, the bit operations (`bit-and`, `bit-or`, `bit-xor`, `bit-not`,
`shift-left`, `shift-right`, and C's `&`, `|`, `^`, `~`, `<<`, `>>`), `list`, `cons`, `car`, `cdr`,
`nth`, `length`, `dict`, `get-attr`, `at` (so `x[i]`), `state-get`,
`state-ref`, `state-exists`, `state-children`, `state-child-names`, `state-info`, `state-data-get`,
`state-json`, `state-root-path`, `state-has-expiry`, `state-is-expired`, `json-parse`,
`json-encode`, `time-now`, and every
standard-library function (§11.4) except `math.random`. The `volume` functions there change only a
volume the expression itself holds, never a stored one; `set-at`, and so `v[x, y, z] <-`, is not on
the read lane.

**Async verbs.** An async verb starts work that may take a while (a network request, a job). A
call parks the program until the work is done and returns its value; the program resumes in a
later drain (§6). Each async verb `NAME` also has `NAME-async`, which returns a future at once;
`await`, `await-all` or `msg-recv` waits for it (§11.6). An async verb is an error on the read
lane.

**Guide:** §2.1, §2.2;
[STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §2.

### 11.2 Special forms

**Registered:** the evaluator (`special_forms.h`, `stackless_evaluator.cpp`), in every program.
**Lanes:** both; the read lane has only the forms §7.5 lists.

A special form's arguments are not evaluated before the form runs; each form says which of them
it evaluates. A form with the wrong number or shape of arguments is a `TypeError` naming the
form. A program cannot rebind a special form's name. `with-lock` (§11.6) looks like one, but it
is a binding the state verbs add, and a program may rebind it.

#### Values and sequence

- `(quote x)`, written `'x`: `x`, not evaluated.
- `(begin e…)`: evaluates each in order; the last value, or nil for `(begin)`.
- `(eval e)`: evaluates `e`, then evaluates that value as an expression in the same scope. A
  string is its own value: `eval` does not parse text.
- `(root)`: the program's top-level expression, as a value. In a generator's body, the body.

#### Conditions

- `(if c then [else])`: evaluates `c`, then one branch. Without `else`, a falsy `c` gives nil.
  More than one `else` form is a `TypeError`.
- `(and e…)`: evaluates left to right and stops at the first falsy value, giving false. Otherwise
  the last value; `(and)` is true.
- `(or e…)`: evaluates left to right and stops at the first truthy value, which it gives.
  Otherwise false; `(or)` is false.
- Passed as a value (`(apply and lst)`), `and` and `or` are functions of arguments already
  evaluated, with the same results.

#### Bindings and functions

- `(set name e)`: binds `name` to the value of `e` in the innermost scope (the program's, a
  function call's, a `let`'s or a handler's), and gives the value. It does not change a binding
  of `name` in an outer scope.
- `(<- place e)`: assigns the value of `e` to `place`, and gives the value.
  - A name: `(set name e)`.
  - `@path`, `@a.{i}` or `(ref seg…)`: `(state-put path e)`, a typed write (§11.5). A string is
    not a place: `(<- "a.b" e)` is a `TypeError` that says to write `@a.b` (2026-12-20).
  - `x[i…]`, which reads as `(at x i…)`: `(set-at x i… e)`, which is `set-nth` on a list and
    `set-attr` on a dict.
  - `(nth xs i)` or `(get-attr d k)`: `(set-nth xs i e)` or `(set-attr d k e)`.

  A place's operands are evaluated, then `e`, as a call's arguments are. A place is checked
  before anything is evaluated, and these are `TypeError`s: a place whose container is a state
  read or a quoted literal, or any other list. A state place in an environment that does not
  bind `state-put` is a `NameError`.
- `(<<- name e)`: assigns `name` in the nearest scope enclosing the current one that binds it,
  and gives the value. When none does, it is a `NameError`. A name bound in a read-only scope (the
  stdlib's) is a `RuntimeError`. The read lane does not have `<<-`.
- `(ref seg…)`: `(state-ref path)`, where `path` is the segments joined with `.`. A segment is a
  string or an integer; anything else is a `TypeError`. Written directly where a form or a verb
  takes a state path, `@a.b`, `@a.{i}` or `(ref seg…)` is that path instead: its segments are
  evaluated and joined, and no node is read, so the node need not exist. So `(state-get @cfg)` is
  `(state-get "cfg")`. The places are:
  - the place of `<-` (above);
  - `with-lock`'s `key`, or an element of a `(list …)` there, and `lock-query`'s prefix (§11.6);
  - the first argument of every `state-*` and `msg-*` verb that takes a path;
  - `data-save`'s path, the inputs of a job's verb and the target of its `-start` form, and the
    data arguments of the `mol.*` and `grid-contours.*` verbs that take a path (§11.7).

  Anywhere else it reads the node: inside another expression (`(state-get (or @cfg "ui"))` gets the
  node that `cfg` names), in a segment, or as an argument of a function of the program's own.
- `(let ((name e)…) body…)`: a new scope. Each `e` is evaluated in order, in the new scope, so a
  binding sees the ones before it. The last body value. A binding that is not `(name e)` is a
  `TypeError`.
- `(lambda (param…) body…)`: a closure over the current scope. A call binds each parameter to its
  argument in a new scope and evaluates the body forms in order. A call with a different number
  of arguments is a `TypeError`.
- `&rest` in a parameter list makes the function take any number of arguments, bound as one list
  to the last parameter. A document SHOULD write it only as `(&rest name)`.
- `(defun name (param…) body…)`: `lambda`, and binds `name` to the closure in the current scope.
  It gives the closure.
- `(return e)`: leaves the innermost function call with the value of `e`.
- `(defmacro name (param…) body…)`: from then on in this program, a call `(name arg…)` is
  replaced by the body with each parameter replaced by its argument, not evaluated (nil for a
  missing one), and the result is evaluated in place.

#### Loops and generators

- `(while c body…)`: evaluates the body forms in order while `c` is truthy. Its value is nil, or
  what `break` gives.
- `(for name coll body…)`: `coll` is a list or a generator; anything else is a `TypeError`. For
  each element in order, binds `name` to it in the current scope and evaluates the body forms.
  Its value is nil, or what `break` gives.
- `(break [e])`: leaves the innermost `while` or `for` with the value of `e`, or nil. It passes
  through `begin`, `let`, `if` and the other forms between.
- `(yield e)`: in a generator's body, gives the value of `e` to the `next`, `for` or `collect`
  that advanced it, and waits there.

#### Classes

- `(defclass Name [Parent] (method (self param…) body…)…)`: binds `Name` to a constructor and
  `Name.__cls_dict__` to the class: a dict with `__name__`, `__super__` (the parent's class dict,
  when there is a parent), and each method as a closure that takes the instance first.
  - `Parent` is a symbol or a one-symbol list. A parent that is not a class is a `NameError`.
  - A class without its own `init` or `finalize` has its parent's; with no parent, `init`
    returns the instance.
  - `(Name arg…)` makes an instance, a dict whose `__class__` is the class dict, calls `init`
    with the instance and the arguments, and gives the instance, whatever `init` returns.
- `(super self method arg…)`: calls `method` (a symbol, not evaluated) of the parent of `self`'s
  class, or the nearest ancestor that has it, with `self` and the arguments. No `__class__` or
  no parent is a `TypeError`; no such method is a `KeyError`.

#### Exceptions

- `(try body… (catch (Type var) handler…)… (finally cleanup…))` and `(raise [e])`: §11.3,
  *Errors and exceptions*.

**Guide:** [STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §2, "Special Forms",
"Generators and Lazy Sequences", "The `break` Statement".

### 11.3 Core built-ins

**Registered:** `builtins::make_default_environment()` (`builtins.cpp`), in every program of
every host. **Lanes:** the action lane has all of them; the read lane has those §11.1 lists.

A program may shadow a built-in's name in its own scope with `set` or `defun`. Other programs
keep the built-in.

#### Arithmetic

| Call | Result |
|---|---|
| `(+ x…)` | the sum; 0 with none |
| `(- x)`, `(- x y…)` | `x` negated; `x` minus the rest; 0 with none |
| `(* x…)` | the product; 1 with none |
| `(/ x)`, `(/ x y…)` | `1/x`; `x` divided by each of the rest, in order |
| `(% x y)` | the remainder, with the sign of `x` |

- Arguments are numbers; anything else is a `TypeError`.
- `+`, `-`, `*` and `%` give an int when every argument is an int, and otherwise a float. `/`
  always gives a float: `(/ 7 2)` is 3.5 and `(/ 6 3)` is the float 2.
- `+` and `*` also take a list of numbers in place of a number, and add or multiply its elements.
- Division by zero, with `/` or `%`, is an `ArithmeticError`.
- An int result that does not fit in 64 bits is not specified.

#### Bits

| Call | Result |
|---|---|
| `(bit-and x y…)`, `(bit-or x y…)`, `(bit-xor x y…)` | the ints combined bit by bit, from the left |
| `(bit-not x)` | every bit of `x` flipped: `(bit-not 0)` is -1 |
| `(shift-left x n)` | `x` shifted `n` bits up, the bits past 64 dropped |
| `(shift-right x n)` | `x` shifted `n` bits down, the sign kept: `x` divided by 2^`n`, rounded down |
| `(& x y…)`, `(\| x y…)`, `(^ x y…)`, `(~ x)` or `~x`, `(<< x n)`, `(>> x n)` | C's names for the same six (Joe, 2026-12-20) |

- Ints are 64-bit two's complement. An argument that is not an int is a `TypeError`; `bit-and`,
  `bit-or` and `bit-xor` take at least two.
- `n` is 0 to 63; another is a `ValueError`.

#### Comparison

| Call | Result |
|---|---|
| `(< x y)`, `(> x y)`, `(<= x y)`, `(>= x y)` | a bool; `x` and `y` are numbers, compared exactly |
| `(= x y)` or `(== x y)`, `(!= x y)` | whether the two are, or are not, the same value |

- Each takes exactly two arguments.
- `<`, `>`, `<=` and `>=` compare two ints, and an int with a float, exactly, without rounding
  the int to a float: `(< 9007199254740992 9007199254740993)` and
  `(< 9007199254740992.0 9007199254740993)` are true. Each is false when either side is NaN.
  Anything but a number is a TypeError.
- `=` is true when both have the same type and value. An int and a float are never equal:
  `(= 1 1.0)` is false.
- Strings, bytes, symbols, booleans and numbers compare by value.
- Lists compare element by element. Dicts compare entry by entry, in order, keys and values, so
  two dicts with the same entries in another order are not equal.
- Closures, generators and host values compare by identity. Two native functions are never
  equal.
- A list or dict that holds itself, or shares parts, is compared without looping.

#### Logic

- `(not x)`: true when `x` is falsy, else false.
- `and`, `or`: special forms (§11.2), and functions when passed as values. `&&` and `||` are
  the same forms under C's names.

#### Strings

| Call | Result |
|---|---|
| `(str x)` | `x` as text: a string as it is, anything else in its printed form (§11.1) |
| `(str-concat x…)` | the arguments joined, each as `str` gives it |
| `(str-fmt format x…)` | the string `format` with each `%N` replaced by argument `N`, counted from 0, as `str` gives it: `(str-fmt "%0 of %1" 3 4)` is `"3 of 4"` |
| `(url-encode x)` | `x` percent-encoded: `A-Z a-z 0-9 - _ . ~` kept, every other byte `%XX` in capitals |
| `(url-decode x)` | each `%XX` decoded and each `+` a space; a `%` not followed by two hex digits stays |

- `(unparse s)` gives a string `s` quoted (*Code*, below). A list's strings are quoted in its
  printed form: `(str (list "a"))` is `"(\"a\")"`.
- In `str-fmt`'s `format`, `%%` is a `%`, and a `%` with no digit after it stays as written. A
  marker may repeat, and an argument no marker names is left out. A marker past the last argument
  is a `ValueError`; a `format` that is not a string is a `TypeError`.
- `url-encode` and `url-decode` take a string; another value is used in its printed form.
- `length` (*Lists*) counts a string's code points. The `string.*` functions (§11.4) do the rest.

#### JSON

| Call | Result |
|---|---|
| `(json-parse text)` | the value JSON `text` (a string or bytes) holds |
| `(json-encode x [indent])` | `x` as JSON text: compact, or `indent` spaces a level |

- An object is a dict in the document's key order, an array a list, a string a string, `true` and
  `false` the booleans, `null` nil.

#### Code

| Call | Result |
|---|---|
| `(parse text [dialect])` | DSL `text` as code: one form as it is, several (or none) in a `begin`. `text` is s-expressions, or clew with `"clew"` ([CLEW.md](CLEW.md)) |
| `(unparse code [dialect [width]])` | `code` as DSL text that `parse` reads back as it: s-expressions, or clew with `"clew"`, lines of `width` columns (96) |

- With `eval`, `parse` runs text: `(eval (parse "(+ 1 2)"))` is 3. It runs nothing itself, and a
  program could already run text with `spawn`; the exec console runs each entry this way.
- Text that does not parse is a `ParseError` with its `line` and `col`. The text is read a slice
  at a time, as a program's text is read inside its process.
- `unparse` writes `'x` for `(quote x)` and `@p` for `(ref "p")`, and strings with escapes. A
  value with no text (a closure, a dict, a list that contains itself) is a `ValueError`, and so is
  text past 1 MiB. Comments aren't part of the code, so they aren't written
  ([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#printing)).
- A number with no fraction and no exponent is an int when it fits in 64 bits, and otherwise a
  float. Any other number is a float. A number too large for a double is an error.
- A repeated key keeps its first place and takes its last value.
- Text that is not valid UTF-8, and a `\u` escape of a lone surrogate, become U+FFFD.
- Malformed text is a `ValueError` whose message names the line and column, with `line`, `col`
  and `offset` fields. A raw control character in a string is malformed.
- Lists and dicts nest at most 512 levels, both ways; deeper is a `ValueError`.
- `json-encode` writes a float in its shortest round-trip form, with `.0` added when that has
  neither a point nor an exponent. Nil is `null`.
- `json-encode` raises a `TypeError` for a symbol, a function, bytes, a generator or a host
  value. It raises a `ValueError` for `nan`, an infinity, a list or dict that contains itself, and
  a string that is not valid UTF-8. A value held twice is written twice.
- `indent` is `true` (2), nil or 0 (compact), or 1 to 10.

#### Lists

| Call | Result |
|---|---|
| `(list x…)` | a new list of the arguments |
| `(car l)` | the first element; an empty list is an `IndexError` |
| `(cdr l)` | a new list of all but the first; `()` for an empty list |
| `(cons x l)` | a new list, `x` and then `l`'s elements |
| `(nth l i)` | the element at index `i`, from 0; out of range is an `IndexError` |
| `(set-nth l i x)` | sets element `i` of `l` in place; gives `x`; out of range is an `IndexError` |
| `(append l x)` | adds `x` to the end of `l` in place, as one element; gives `l` |
| `(slice l start [end])` | a new list of the elements from `start` up to `end` (the length by default); each index clamped to `0..length` |
| `(del-nth l i)` | removes element `i` of `l` in place; gives it; out of range is an `IndexError` |
| `(length x)` | a list's elements, a string's code points, or a dict's entries |

#### Dicts

| Call | Result |
|---|---|
| `(dict k v …)` | a new dict of the pairs, in order. A key that is not a string is used in its printed form. An odd number of arguments is a `TypeError` |
| `(get-attr d k)` | the value of key `k`; a missing key is a `KeyError` |
| `(set-attr d k v)` | sets `k` to `v` in place, adding the key at the end if it is new; gives `v` |
| `(del-attr d k)` | removes `k` in place; gives its value; a missing key is a `KeyError` |

#### Indexing

| Call | Result |
|---|---|
| `(at x i j…)`, written `x[i, j…]` | `x[i][j]…`: in a list, the element at int index `i` (as `nth`); in a dict, the value of string key `i` (as `get-attr`). A volume takes three ints, `v[x, y, z]`: a voxel |
| `(set-at x i… k v)` | sets `k` in what `x[i…]` gives, as `set-nth` or `set-attr` does, or the voxel `v[x, y, z]` of a volume (§11.4); gives `v`. `(<- x[i… k] v)` calls it |

- An index out of range is an `IndexError`, a missing key a `KeyError`, and anything else
  (an int key in a dict, a string index in a list, two ints in a volume, indexing a number) a
  `TypeError`.

- A key given twice to `dict` is kept twice; `get-attr`, `set-attr` and `del-attr` act on the
  first.
- A built-in exception class (*Errors and exceptions*) is read-only: `set-attr` or `del-attr` on
  one is a `TypeError`.
- `collections.dict-keys`, `dict-values` and `dict-merge` (§11.4) list and merge dicts.

#### Types and conversion

| Call | Result |
|---|---|
| `(type-of x)` | the type's name (§11.1) |
| `(is-null x)` | whether `x` is nil |
| `(is-int x)`, `(is-float x)`, `(is-string x)`, `(is-bytes x)`, `(is-list x)` | whether `x` has that type |
| `(int x)` | an int: an int as it is; a float truncated toward zero; a bool 1 or 0; a string, the number it holds, truncated as a float is |
| `(float x)` | a float: a float as it is; an int widened; a bool 1.0 or 0.0; a string, the number it holds |
| `(bool x)` | a bool, as C converts a value: false for nil, `#f`, 0, 0.0, `""`, `b""`, an empty list and an empty dict, and for the strings `"#f"` and `"false"`; true for anything else |

- `int` and `float` read the whole string, less the spaces, tabs and line breaks around it, as a
  program's number is read (`0x`, `0o` and `0b`, exponents, `inf` and `nan`), except that leading
  zeros are decimal: `(int "0xFF")` is 255, `(int "08")` 8 and `(int "2.5")` 2. Any other string,
  `"12px"` or `""` say, is a `ValueError`. Any type the table does not name is a `TypeError`.
- `int` of `nan`, an infinity or a float outside the int range is a `ValueError`.
- So a value's text reads back as the value: `(int (str n))` is the int `n`, `(float (str x))` the
  float `x`, and `(bool (str b))` the bool `b`.
- `isinstance`: *Objects*.

#### Generators

| Call | Result |
|---|---|
| `(generator f)` | a generator that runs closure `f`'s body; each `yield` gives a value |
| `(range end)`, `(range start end [step])` | a generator of ints from `start` (0) up to, not including, `end`, by `step` (1) |
| `(next g)` | the next value, or nil once `g` is exhausted |
| `(gen-done? g)` | whether `g` is exhausted |
| `(generator? x)` | whether `x` is a generator |
| `(collect g)` | a list of every value left in `g` |

- `generator` takes a closure; `next`, `gen-done?` and `collect` take a generator; anything else
  is a `TypeError`.
- `range` takes ints; a step of 0 is a `ValueError`. A negative step counts down.
- A generator is used once: a value it has given is not given again.
- An exception raised in a generator's body ends the generator and is raised where it was
  advanced.
- A generator's body may not use `with-lock`. Its `(fork)` is a `RuntimeError` with `reason`
  `"data-job"`: the call advancing the generator waits on the body, so a child could not finish
  it.

#### Objects, apply and send

| Call | Result |
|---|---|
| `(apply f l)` | `f` called with the elements of list `l` as its arguments |
| `(send obj "method" arg…)` | the method of `obj`'s class, or of the nearest ancestor that has it, called with `obj` and the arguments |
| `(isinstance x Class)` | whether `x` is an instance of `Class` or of a class derived from it |

- `apply`'s `f` is a closure or a native function. Its call runs as the program's own steps.
- `send`'s `obj` is a dict with `__class__`; without one it is a `TypeError`. A missing method is
  a `KeyError`; a value that is not a function is a `TypeError`.
- `isinstance`'s `Class` is a class's constructor (what `Name` is bound to) or its class dict;
  anything else is a `TypeError`. It works for every class, not only exceptions.

#### Errors and exceptions

An exception is an instance of `Exception` or of a class derived from it. Its fields:

| Field | Meaning |
|---|---|
| `message` | a string |
| `data` | what the raiser attached; nil by default |
| `cause` | the exception being handled when this one was raised, or nil |
| `origin` | `"dsl"`, `"builtin"`, `"native"`, `"python"`, `"async"` or `"wasm"` |
| `traceback` | the expressions being evaluated at the raise, innermost last, at most 64 |

One from a native function also has `function`. A C++ exception of no mapped type is a
`NativeError` with `native_type`, and a Python one a `PythonError` with `python_type`.

The forms and functions:

- `(raise e)` raises `e`, which MUST be an exception; anything else is a `TypeError`. `(raise)` in
  a handler raises again the exception it handles; elsewhere it is a `RuntimeError`.
- `(try body… (catch …)… (finally cleanup…))`:
  - The body runs as a `begin`. If it finishes, the `try` gives its value.
  - If it raises, the catch clauses are tried in order. `(catch (Type var) handler…)` matches an
    instance of `Type` or of a class derived from it. `(catch (Type) …)` binds nothing.
    `(catch (var) …)` catches every exception. A lone symbol is a class when it names one where
    the `try` is, and otherwise the variable.
  - `Type` is looked up when its clause is tried. A name that is not a class is a `NameError`,
    which replaces the exception being matched.
  - The first match runs its handler in a scope of its own, with `var` bound, and the `try` gives
    the handler's value. With no match the exception goes on.
  - `finally`, the last clause, runs whenever control leaves the `try`: the body or a handler
    finished, an exception left, or a `return` or `break` passed through. Its value is dropped.
    An exception, `return` or `break` in it replaces what was leaving.
  - A `try` needs at least one `catch` or a `finally`.
- `(error message [data])` is `(raise (RuntimeError message data))`. A message that is not a
  string is used in its printed form.
- `(assert c [message [data]])` gives nil when `c` is truthy. Otherwise it raises an
  `AssertionError` whose message is `assertion failed`, or `assertion failed: <message>`, with
  `data`. Its traceback ends at the `assert` form.
- `(Class message [data])` makes an exception of a built-in class, and so does a derived class
  whose `init` calls its parent's.

The built-in classes:

| Class | Parent | Raised for |
|---|---|---|
| `Exception` | | the root |
| `RuntimeError` | `Exception` | `error`; a native failure with no better class |
| `TypeError` | `Exception` | a wrong type or argument count; a malformed form; calling a non-function |
| `ValueError` | `Exception` | a well-typed but invalid value |
| `NameError` | `Exception` | an undefined name |
| `KeyError` | `Exception` | a missing key, method or attribute |
| `IndexError` | `Exception` | an index out of range |
| `ArithmeticError` | `Exception` | division by zero; an overflow a verb checks |
| `MemoryError` | `Exception` | the per-call allocation limit |
| `ParseError` | `Exception` | source that does not parse; adds `line` and `col` |
| `TimeoutError` | `Exception` | a wait that ran past its timeout |
| `NativeError` | `RuntimeError` | a C++ exception of no mapped type |
| `PythonError` | `RuntimeError` | a registered Python function's exception |
| `WasmError` | `RuntimeError` | a WebAssembly guest's trap |
| `LockError` | `RuntimeError` | a `with-lock` refused; `reason`, `key`, `mode` |
| `DeadlockError` | `LockError` | a lock wait that would close a cycle; `cycle` |
| `PermissionError` | `Exception` | a verb, channel or lock key the program is not allowed |
| `AssertionError` | `Exception` | `assert` |
| `RecursionError` | `RuntimeError` | a call back into a script engine from inside one of its calls |

- The built-in classes are read-only. A program that defines a class of the same name binds the
  name in its own scope and leaves the built-in one alone.
- An exception no `try` catches ends the program. Ariadne reports it with its class, message and
  traceback (§7.5: the reader warns).
- A step, time or memory budget, a kill and an interrupt are not exceptions (§11.1).

#### Hashing and randomness

| Call | Result |
|---|---|
| `(sha256 x)` | the SHA-256 digest of `x`, as 32 bytes |
| `(sha256-hex x)` | the same digest as 64 lowercase hex digits |
| `(random-token n [encoding])` | `n` bytes (1 to 256) from the operating system's secure random source, as text: unpadded base64url (the default) or `"hex"` |

- `x` is a string (its UTF-8 bytes) or bytes; anything else is a `TypeError`.
- A count that is not an int is a `TypeError`; one outside 1 to 256, or another encoding, is a
  `ValueError`.
- None of the three is on the read lane. `math.random` (§11.4) is not a secure source.

#### Print

- `(print x…)` writes one line to the host's standard output: the arguments' printed forms
  (§11.1), separated by spaces. A string prints quoted. It gives nil. Lines printed by several
  programs at once never interleave.
- When standard output is a terminal, each control character in the line is written as `\xNN`:
  the C0 controls but tab and newline (and a carriage return before a newline), DEL, the C1
  controls, and bytes that are not UTF-8. So a document's text cannot drive the user's terminal
  (retitle it, write its clipboard, clear it). To a pipe or a file the line goes as it is.
- While a host's full-screen UI owns standard output (`ari run`), the line goes to the host's log
  instead, escaped, and is counted and listed when the UI closes (ARIADNE.md §2.4).
- `(eprint x…)` is `print` to standard error: the same line, escaped when standard error is a
  terminal, and to the host's log under a full-screen UI.
- A process whose `stdout` (or `stderr`, for `eprint`) is bound (§11.6, "stdin, stdout and
  stderr") sends the line there instead, newline included, as one `text/plain` message.

**Guide:** [STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §2,
"Built-in Functions", "Exceptions";
[STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md) §2.

### 11.4 The standard library

**Registered:** `stdlib.cpp`, a frozen scope behind every default environment, in every program
of every host (`volume.new` and `volume.from-list` by `register_intrinsics`, as §11.5's verbs are).
**Lanes:** the action lane has every function; the read lane has every one but
`math.random`.

Every name carries its module's prefix, so none clashes with a core built-in. A program that
binds a stdlib name shadows it in its own scope only. A wrong number of arguments or an argument
of the wrong type is an error. Functions that build a list, a string or bytes do their work in
slices, under the program's budget, and are held to the per-call allocation limit (§11.1).

#### `string`

Indices and lengths count code points.

| Function | Arguments | Result |
|---|---|---|
| `string.length` | s | its code points, an int |
| `string.byte-length` | s | its bytes, an int |
| `string.char-at` | s i | code point `i` as a string; `i` out of range is an error |
| `string.substring` | s start [len] | `len` code points from `start`, or to the end; past the end `""` |
| `string.upper`, `string.lower` | s | ASCII letters changed; other text as it is |
| `string.trim` | s | without leading and trailing space, tab, CR and LF |
| `string.starts-with`, `string.ends-with`, `string.contains` | s t | a bool |
| `string.split` | s [delim] | a list of the parts between each `delim` (a space by default); `""` splits into code points |
| `string.join` | list sep | the list's strings joined by `sep`; an element that is not a string is an error |
| `string.replace` | s from to | every `from` replaced by `to`; an empty `from` gives `s` |
| `string.encode` | s [encoding [`{errors}`]] | `s` as bytes: its UTF-8, or a byte a code point in a code page (below) |

#### `bytes`

| Function | Arguments | Result |
|---|---|---|
| `bytes.length` | b | its octets, an int |
| `bytes.byte-at` | b i | octet `i`, an int 0 to 255; out of range is an error |
| `bytes.slice` | b start [len] | `len` octets from `start`, or to the end; past the end empty |
| `bytes.concat` | b… | the arguments joined |
| `bytes.decode` | b [encoding] | a string: in UTF-8 (the default), bytes that are not valid UTF-8 are an error; in a code page every byte decodes |
| `bytes.from-list` | list | bytes, one for each element, an int 0 to 255 |
| `bytes.to-list` | b | a list of its octets, each an int 0 to 255 |

- **Encodings** (`string.encode`, `bytes.decode`): `utf-8` (`utf8`, the default), and the
  single-byte code pages `latin-1` (`latin1`, `iso-8859-1`), `cp1250` (`windows-1250`), `cp1251`
  (`windows-1251`) and `cp1252` (`windows-1252`), the case ignored. Any other is a `ValueError`.
- In a code page each byte is one code point. `bytes.decode` never fails there: a byte the page
  leaves undefined (cp1252's 0x81, 0x8D, 0x8F, 0x90 and 0x9D) decodes to the C1 control of the
  same value (U+0081 …), as the WHATWG Encoding Standard has it, so any bytes decode and encode
  back to themselves. `string.encode` writes one byte a code point, and a code point the page has no byte for is a `ValueError`, or
  `?` with the options `{"errors" "replace"}` (`errors` is `strict`, the default, or `replace`).
- In `latin-1` each byte is the code point of the same value, so any bytes go to text and back.
- `bytes.from-list`: an element that is not an int is a `TypeError`, and one outside 0 to 255 a
  `ValueError`.

#### `math`

| Function | Arguments | Result |
|---|---|---|
| `math.sqrt`, `math.log` | x | the square root; the natural logarithm; a float |
| `math.sin`, `math.cos`, `math.tan` | x (radians) | a float |
| `math.pow` | x y | `x` to the power `y`, a float |
| `math.abs` | x | an int for an int, else a float |
| `math.floor`, `math.ceil`, `math.round` | x | an int; `round` takes a half away from zero |
| `math.min`, `math.max` | x y… | the least or greatest, a float |
| `math.clamp` | x lo hi | `x` held to `lo..hi`, a float |
| `math.pi`, `math.e` | none | the constant, a float |
| `math.random` | none | a float in [0, 1), not from a secure source |

#### `collections`

| Function | Arguments | Result |
|---|---|---|
| `collections.map` | list f | a list of `(f x)` for each element |
| `collections.filter` | list f | a list of the elements for which `(f x)` is truthy |
| `collections.reduce` | list f init | `(f acc x)` folded from the left, starting at `init` |
| `collections.zip` | a b | a list of two-element lists, as long as the shorter |
| `collections.flatten` | list | its elements, with the elements of each list among them in its place, one level |
| `collections.sort` | list | a new list, sorted, stable |
| `collections.sort-by` | list key [desc] | a new list of rows by `key`, stable, descending when `desc` is truthy |
| `collections.reverse` | list | a new list, reversed |
| `collections.range` | [start] stop [step] | a list of ints, as `range` gives them; a step of 0 is an error |
| `collections.unique` | list | the first occurrence of each value, in order, equal as `=` says |
| `collections.dict-keys`, `collections.dict-values` | d | a list of its keys, or values, in order |
| `collections.dict-merge` | d1 d2 | a new dict: `d1`'s entries, then `d2`'s; a key both have keeps `d1`'s place and takes `d2`'s value |

- `map`, `filter` and `reduce` take the list first. `f` is a closure or a native function; a
  closure runs as the program's own steps, under the read lane's rules when called there.
- `sort` orders any list, whatever it mixes: nil first; then numbers by value, ints and floats
  together and exactly (2^53 + 1 after 2^53.0, which equals 2^53), NaN after every other number;
  then strings by their bytes; then every other value (a bool, a list, a dict, a function), in
  the order it came. These are the ranks `sort-by` gives its keys.
- `sort-by`'s `key` is a string, a dict element's field, or an int, a list element's index;
  anything else is an error. Numbers compare by value, as `sort` orders them (NaN after every
  other number), and come before strings. Strings compare naturally: a run of digits against a
  run of digits by its number, so `"1.9"` comes before `"1.10"`; otherwise by bytes. An element
  without the key, or with a nil one, sorts first ascending and last descending; any other value
  sorts after the strings. Descending reverses the whole order, so a NaN key comes first among
  the numbers.

#### `volume`

| Function | Arguments | Result |
|---|---|---|
| `volume.new` | dims type [box] | a volume of zeros |
| `volume.from-list` | dims type values [box] | a volume of `values`, a flat list with `x` fastest |
| `volume.to-list` | v | that list |
| `volume.dims` | v | `(nx ny nz)`, ints |
| `volume.type` | v | its voxel type's name, a string |
| `volume.box` | v | `(x0 y0 z0 x1 y1 z1)`, floats |
| `volume.set-box` | v box | sets the box; gives `v` |
| `volume.spacing` | v | the distance between voxels on each axis, three floats; 0 on an axis of one voxel |
| `volume.min`, `volume.max` | v | the least and the greatest voxel; a NaN is passed over unless it is the first voxel |
| `volume.copy` | v | an independent volume |
| `volume.fill` | v x | sets every voxel to `x`; gives `v` |
| `volume.sample` | v x y z | the value at a point in world coordinates, a float, interpolated linearly on each axis; outside the box is a `ValueError` |
| `volume.sub` | v origin dims | a new volume of `dims` voxels from voxel `origin`, each at its place in the world; past the end is an `IndexError` |

- `dims` and `origin` are lists of three ints. Each of `dims` is from 1 to 2^20, and at most 2^40
  voxels in all. `box` is a list of six finite numbers, the near corner and then the far one, and
  is `(-0.5 -0.5 -0.5 0.5 0.5 0.5)` when not given.
- `type` is `"unsigned char"`, `"unsigned short"`, `"unsigned int"`, `"float"`, `"double"`,
  `"uint64"`, `"char"` (signed), `"int"` or `"int64"`. A `float` or `double` volume reads floats
  and takes an int or a float. Any other reads ints and takes only an int in its type's range:
  anything else is a `ValueError`, never clamped, wrapped or converted.
- `v[x, y, z]`, `volume.set-box` and `volume.fill` change the program's volume, and every holder of
  that value sees it, as with a list. A volume something else holds too (the state tree, an async
  verb, another program) is copied first, and the change goes to the copy. So a stored volume
  changes only when a program stores one.
- A volume's bytes are held to the allocation limit (§11.1) when it is made or copied, and count
  toward the program's memory limit while the program holds it. One a program only reads counts
  toward neither.

**Guide:** [STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §11.

### 11.5 State verbs

**Registered:** `register_intrinsics` (`intrinsics.cpp`), in every program of every host.
**Lanes:** the action lane has all of them; the read lane has the readers §11.1 lists.

**Paths.** Every path a state verb takes is relative to the program's scope (§7.2, §7.3). It is a
string, or `@a.b` written in its place, which is the path and not the node's value (§11.2, `(ref
seg…)`). A path is split on `.`; each segment is trimmed and empty ones are dropped. The empty path
names the scope's own node. A read sees through a hole (§7.3) to its target, and a write through a
read-write hole writes the target. Each node holds text; a node that was never written is absent.

#### Reading

| Call | Result |
|---|---|
| `(state-get p)` | the node's text; nil when it is absent |
| `(state-ref p)` | the node's value as its type says: a `bool` node a bool, an integer node an int, a float node a float, any other its text; nil when it is absent. `(ref seg…)` calls it |
| `(state-exists p)` | whether the node exists |
| `(state-children p)` | a list of every node under `p`, its descendants included, in pre-order, each by its full name from the application's root; `()` when `p` is absent |
| `(state-child-names p)` | the names of `p`'s own children, in name order; `()` when `p` is absent |
| `(state-info p)` | the node's record, a dict (below); nil when it is absent |
| `(state-root-path)` | the program's scope, as a path from the application's root; `""` for none |
| `(state-json p)` | the subtree's values as JSON text, keyed by paths relative to `p` (`""` for `p`'s own), then the typed values' paths by type name in `".types"`; nil when absent |
| `(state-data-get p)` | a copy of what the node's data channel holds; nil when nothing |

- A full name from `state-children` starts with the scope. A program makes it relative by
  removing `(state-root-path)` and the dot after it.
- `state-data-get` returns a value the program stored as a deep copy, octets stored there as
  bytes, and any other host value as a data object. An instance of a class comes back as an
  instance of the program's own class of that name, the one the name means where the program
  calls `state-data-get`, if that class's chain of parent names is the stored one; its fields are
  the stored ones, and no `init` runs. Without such a class it is a dict of the fields whose
  `__class__` is the list of class names, most-derived first.
- `state-info`'s record is what the state inspector shows: `path` (normalized), `name`, `value`,
  `type` (the value's type name: `"std::string"` for text, `"int"`, `"double"`, `"bool"` and so
  on for a value the host wrote typed, `""` for a node never written), `data_type` (`""` for
  none), `comment`, `hidden`, `read_only`, `properties` (a dict of strings: `min`, `max`, `unit`
  ...), `modified` (seconds since 1970 UTC, 0 for never), `revision` (a count that moves with
  each change of its value or data), `children` (a count), `link`, `link_mode` and
  `link_writable` (the last hop's own: `""`, `"transparent"` or `"opaque"`), `expires` (seconds
  since 1970 UTC, or nil) and `expired`. The value, type and children are those of the node a
  read lands on, a hole's target.
- `state-json` writes one JSON object: an entry for each node of the subtree that holds a value,
  and for each node below `p` that holds neither a value nor children, in pre-order with children
  in name order, each value as a string. When values in the subtree have a type other than text
  (`state-info`'s `type` neither `""` nor `"std::string"`, such as an `int` or a `bool` that
  `state-put` wrote), a last entry, `".types"`, lists their paths by type name, the type names in
  name order and every value `""`: `".types": {"bool": {"on": ""}, "int": {"n": "", "a.b": ""}}`.
  With no such value there is no `".types"` entry. `(json-parse (state-json p))` is so a dict of
  path to string whose last key, when there are typed values, is `".types"`: a dict of type name
  to a dict of path to `""`.

#### Writing

| Call | Result |
|---|---|
| `(state-set p x)` | writes `x` as the node's text, making the node and its parents as needed; nil |
| `(state-delete p)` | removes the node and its subtree; nil |
| `(state-data-set p x)` | stores `x` on the node's data channel; nil |
| `(state-set-tree p x)` | writes a value of dicts, lists and scalars as the subtree at `p`; nil |
| `(state-from-json p text)` | sets each value of JSON `text` (as `state-json` writes it) under `p`, a typed one with its type; nil |
| `(state-set-typed p x [type])` | writes `x` as a value of the node's own type, or of `type`, keeping the type; the text stored |
| `(state-put p x)` | writes `x` typed: as the node's type when it fits, else as its own; `x`. `(<- @p x)` calls it |

- `state-set` writes a string as it is, an int as its digits, a float in its shortest form
  (§11.1), a bool as `true` or `false`, nil as `""`, and any other value in its printed form.
- `state-delete` removes the node itself: a hole's node, not its target. An empty or absent path
  does nothing, so a program cannot remove its scope's node.
- `state-data-set` stores nil, a bool, a number, a string or a symbol as it is, bytes as their
  octets, and anything else as a deep copy. A closure, a native function, a generator, a future
  or a lock form, at any depth, is a `RuntimeError`, and the node is left as it was. An instance
  of a built-in exception class is copied. An instance of any other class is stored as its fields
  and its class's chain of names, without its methods.
- `state-set-tree`: a dict's keys and a list's indices name child nodes; a scalar is written as
  `state-set` writes it; a list's node holds its length and a dict's `""`. The subtree is
  replaced: a child the value does not name is removed. A node whose text does not change is not
  written. The whole value is checked first, so a value that cannot be written changes nothing.
  A value other than nil, a bool, a number, a string, a list or a dict is a `TypeError`. A key
  that is empty, holds a `.` or starts or ends with a space, a list or dict that contains itself,
  nesting deeper than 512, and an empty path are `ValueError`s.
- `state-from-json` checks the whole document first; a malformed one changes nothing and is an
  error naming the line. Of a document as `state-json` writes it, each entry's value that is not
  empty is set at the path its key names under `p`, a number as written and `true`, `false` and
  `null` as those words. An entry that `".types"` lists is set with that type, so `state-ref`
  reads it back as the type it had; `".types"` itself sets nothing. A document without it sets
  every value as text.
- `state-put` keeps the node's type when `x` fits it: an int in an integer or float type, a
  float in a float type, a bool in `bool`, a one-character string in `char`, and nil, as false,
  in `bool`. Otherwise the node takes `x`'s own type: an int is `int` (`int64` beyond an `int`),
  a float `double`, a bool `bool` (stored as `1` or `0`), a string `std::string`, and nil the empty
  string. A list, dict or other value is a `TypeError`, and nothing is written. A read-only node
  is a `PermissionError`.
- `state-set-typed` is the state inspector's write-back. An integer type (`int`, `unsigned int`,
  `int64` ...) takes an integer in its range, stored as its digits; `float` and `double` a
  number, in its shortest form; `bool` `true`, `false`, `1` or `0`, stored as `1` or `0`; `char`
  one character; any other type the text as it is. The node keeps its type, where `state-set`
  makes it `"std::string"`; with `type`, it takes that one. A write that changes only the type is
  a change: watches fire, and peers get the new type. An absent node with no `type` is written as
  `state-set` writes it. A value not of the type is a `ValueError` and a read-only node a
  `PermissionError`; neither writes anything.

#### Atomic updates

Each reads and writes one node with no other write between: not another program, not the host.

| Call | Result |
|---|---|
| `(state-incr p [delta])` | adds `delta` (1) to the node's number and gives the new one |
| `(state-cas p expected new)` | when the node's text equals `expected`, writes `new` and gives true; else false |
| `(state-swap p new)` | writes `new` and gives the text it replaced, nil for absent or `""` |

- Scalars compare and store as `state-set` writes them, but for a bool (below). Nil as `expected`
  matches an absent or empty node, and nil as `new` stores `""`. A list or dict is a `TypeError`.
- `state-incr` reads the node as a number literal; an absent or empty node is 0, and other text is
  a `ValueError` that leaves the node. An int plus an int stays an int, and an overflow is an
  `ArithmeticError`; otherwise the sum is a float. A delta that is not a number is a
  `ValueError`.
- `state-cas` makes an absent node only when `expected` is nil; `state-swap` and `state-incr`
  always make it.
- A path through a read-only hole is an error: these verbs never write the hole's own node.
- A write whose new text equals the old one succeeds without writing.
- A node keeps its type when the new text is already that type's stored form, as
  `state-set-typed` would store it: an `int` counter stays an `int` after `state-incr`, and a
  `bool` stays a `bool` after `(state-swap p "0")`. Otherwise the node becomes text
  (`"std::string"`), as `state-set` makes it: an `int` bumped by 0.5, or past the type's range.
- `state-cas` and `state-swap` compare and store a bool in the form the node's type keeps: `1` or
  `0` on a `bool` node, which stays a `bool`, and `true` or `false`, as `state-set` stores them, on
  any other. So `(state-cas p #f #t)` matches a `bool` node's `0`.

#### Watches

| Call | Result |
|---|---|
| `(state-watch p f)` | an int id. From then on, while the program runs, each change of the node's text interrupts it to call closure `f` |
| `(state-unwatch id)` | true when the watch existed, and removes it |

- `f`'s first parameter, if it has one, is bound to `p` as written; a second, to `""`.
- An exception `f` does not catch is raised in the program where it was interrupted.
- `state-watch` makes the node when it is absent.

#### Expiry

| Call | Result |
|---|---|
| `(state-expire p seconds)` | marks the node to expire `seconds` from now; nil |
| `(state-expire-at p time)` | marks it to expire at an ISO 8601 time; nil |
| `(state-has-expiry p)`, `(state-is-expired p)` | a bool; false for an absent node |
| `(state-clear-expiry p)` | removes the mark; nil |
| `(state-sweep-expired [p])` | removes every expired node under `p` (the scope by default); how many |

- `state-expire`, `state-expire-at` and `state-clear-expiry` on an absent node are errors.
- An expired node stays, and `state-is-expired` says so, until a sweep removes it.
  `state-delete` sweeps nothing.

**Guide:** §7; [STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §5.

### 11.6 Processes, messages, time and locks

**Registered:** `register_intrinsics` (`intrinsics.cpp`), `register_lock_intrinsics`
(`lock_intrinsics.cpp`) and `register_snapshot_intrinsics` (`snapshot_intrinsics.cpp`), in every
program of every host. **Lanes:** the action lane; `time-now` is also on the read lane.

#### Messages

| Call | Result |
|---|---|
| `(msg-send ch payload [content-type])` | sends `payload` (any data: nil, a bool, an int, a float, a string, bytes, a symbol, or a list or dict of them) on channel `ch`; gives `{status path}` |
| `(msg-recv ch)` | the next message on `ch`, waiting for one if none is queued |
| `(msg-pending ch)` | how many messages wait on `ch`, an int |
| `(msg-close ch [code [reason]])` | ends `ch`; `#t` when it was open, `#f` when it was closed already |
| `(msg-stats ch)` | `ch`'s queue, policy, counts and end, a dict |

- A channel name resolves as §8.1's `channels:` says: one starting with `#` is the runtime's; one
  with a leading `/` is the application's (a declared global); any other is private to the
  program's scope, unless a mount granted it. An undeclared channel under a `channels:` policy
  fails (§8.1). A `msg-send` on a channel a mount granted read-only fails with a
  `PermissionError`, and nothing is sent (§7.3).
- A receiver gets `{status path content_type payload}`. The payload is the value sent, with its
  type: a string stays a string, bytes stay bytes, an int an int, a float a float (`2.0` is not
  `2`), a symbol a symbol. A list or dict is a copy: the sender and the receiver do not share it.
  The content type defaults to `text/plain` for a string, `application/octet-stream` for bytes and
  `application/cbor` for any other value, which is how it crosses the state tree's message bus.
- A content type given for a value that is neither a string nor bytes MUST be `application/cbor`
  or end in `+cbor`; any other is a `ValueError`, and nothing is sent.
- A closure, a native function, a generator or a host object, at the top or nested in a list or
  dict, is a `TypeError` that names it, and nothing is sent. A list or dict nested deeper than 64
  levels, or one that holds itself, is a `ValueError`, and nothing is sent.
- `status` is `"delivered"`, or `"error"`; a channel whose home refused the message adds
  `reason`.
- `msg-recv` of a future waits for it, as `await` does.
- `msg-pending` of a channel whose home is another execution group (a document channel, from one
  of an isolated document's action or spawn groups, [ARIADNE.md](ARIADNE.md) 2.5) gives the count
  that group published at the end of its last pump.
- A program that is a single `msg-recv` call, standing in no other form, is an error: the call
  needs a form around it to take its value.
- **A channel's capacity and full policy** (§8.1's `capacity:` and `full:`). A channel declares
  none unless its entry gives one, and then keeps 1024 messages and drops a message past that.
  When a `msg-send` finds no receiver waiting and no room:
  - `drop` drops the message and counts it, and the send gives `{status path}` as usual;
  - `refuse` gives `{status "error" path reason "full"}`, and nothing is sent;
  - `wait` makes the sender wait, behind any sender already waiting, until a receive makes room
    or the channel closes. `(ps)` shows such a sender waiting on `send <channel>`. A program with
    a time limit (an action's `ariadne.limits.action_max_time`) waits at most what is left of it,
    and then it ends as the time limit ends a program (`time_limit_exceeded`), which no `try`
    catches.

  A channel that is empty takes any one message, so a message larger than a byte capacity still
  passes, alone. A document's policies hold from its load, at the execution group that keeps its
  channels, whoever uses them: a channel it only receives on, or that only the host posts to, holds
  its policy too. Only a program's send is refused or made to wait: a host's post, or a send from
  another execution group, is dropped and counted when the channel is full.
- **A channel's tee** (§8.1's `tee:`). Each message the channel takes, when a send queues it or
  hands it to a receiver or when a waiting sender goes on, is copied to each target, as a message
  of its own; a message dropped, refused or sent to a closed channel makes none. A copy goes one
  hop: the target's own `tee:` does not copy it. The target's policy settles the copy: a full
  `drop` or `refuse` target drops it and counts it in its `dropped`. A full `wait` target in the
  channel's execution group makes a program's `msg-send` wait until the channel and the target
  both have room, as a full `wait` channel does, time limit included; waiting senders go on in the
  order they began to wait, across the channel and its targets. A host's post, a send from another
  execution group, and a target in another group never wait: a full `wait` target drops the copy
  and counts it. A full channel whose own `full` is `drop` or `refuse` answers at once, as it
  would with no `tee:`, whatever its targets hold. A close of the
  channel leaves its targets open; a close of a `wait` target lets the senders it held go on.
- **A channel's end** (`msg-close`). The code is one of `room-stream-close`'s: `done` (the
  default), `refused`, `flow`, `gone`, `limit` or `error`; any other is a `ValueError`. A
  runtime channel (`#`) can't be closed. After a close:
  - receivers still take what was queued;
  - then `msg-recv` gives nil after `done`, and after any other code raises `RuntimeError`
    `msg-recv: <code>: <reason>`, with the fields `code` and `reason` (`the stream ended` when
    the close gave none, as `room-stream-read`'s);
  - every program waiting on the channel wakes, in another execution group too: a receiver as
    above, a waiting sender with `{status "error" path reason "closed"}`, its message dropped;
  - a send gives `{status "error" path reason "closed"}`.

  A refused send's `path` is the channel as the program named it. `msg-close` of a channel whose
  home is another execution group is a `RuntimeError`. A document's own channels open again,
  with no policy until declared, when it is loaded again or unloaded: an end or a policy doesn't
  outlive its document. A `global:` channel's stays.
- `msg-stats` gives `queued`, `bytes` (the queued payloads' bytes), `capacity`, `unit`
  (`"messages"` or `"bytes"`), `full`, `copies` (how many targets its `tee:` copies to),
  `declared`, `closed`, `code` and `reason` (nil while
  open); a channel with a policy or an end adds `sent`, `dropped`, `refused`, `waited` and
  `senders` (waiting now). A channel whose home is another execution group gives `remote #t` and
  only its `queued`, as `msg-pending` does.
- A document with a channel that has a policy or an end, or a program waiting to send, can't be
  moved to another process yet ([ARIADNE_SHELL.md](roadmap/ARIADNE_SHELL.md) SH17's move): the
  move is refused, naming the channel.

#### stdin, stdout and stderr

`stdin`, `stdout` and `stderr` are reserved channel names: a `channels:` policy and its lint take
them undeclared ([ARIADNE.md](ARIADNE.md) §8.5). A process may carry a **binding** that points
each at a channel, or at `null`. A process without one keeps today's path for all three, and the
document's own processes have none yet.

| Call | Result |
|---|---|
| `(read-line)` | the next `stdin` message's payload without its line end, waiting for one; nil at `stdin`'s end, or with no binding |
| `(stdio)` | `{stdin stdout stderr}`: each name's channel key, `"null"`, or nil for a name that keeps today's path |
| `(spawn-opts opts source)` | `spawn`, with `opts` a dict: `stdio`, `name`, `priority` |
| `(spawn-isolated-opts opts source)` | `spawn-isolated`, with `opts` a dict: `stdio`, `name`, `priority`, `args` |

- `spawn`, `spawn-isolated`, `fork` and `restore` copy the caller's binding. `opts`' `stdio` is a
  dict that maps a name to `"inherit"` (the default; nil too), `"null"`, the caller's own `stdin`,
  `stdout` or `stderr` of the same direction, a key `(stdio)` gave, or a channel name. A channel
  name is checked as `msg-send` (for `stdout` and `stderr`) or `msg-recv` (for `stdin`) checks
  it: an undeclared channel under a policy is a `RuntimeError`, a `/` channel in a sandbox and a
  read-only grant as `stdout` or `stderr` are a `PermissionError`, and a `#` channel is a
  `ValueError`. A name that is not one of the three, an option that is not listed, or a slot of
  the other direction raises too. A child of `spawn-isolated-opts` bound to a channel runs beside
  its parent, never in a spawn group.
- Through a bound name, `print` and `eprint` send one `text/plain` message a line. On a full
  `wait` channel the program waits, as `msg-send` does; where it can't (a generator's body), the
  line goes past the capacity. On a closed channel they raise `RuntimeError` with the close's
  `code` and `reason`, a program already waiting there included.
- `read-line`'s line end is one trailing `\n` and a `\r` before it: `"a\r\n"` reads as `"a"`, and
  `"\n"` as `""`, which is true in a condition. A lone `\r` stays, and so does bytes (a `stdin`
  read in chunks). `msg-recv` on `stdin` gives the exact payload.
- `read-line` raises `RuntimeError` with the code and reason after a close other than `done`,
  and where a program cannot wait with nothing queued (a generator's body).
- Through a bound name `msg-send` on `stdout` or `stderr` takes the data it takes on a channel,
  and sends it on the channel alone, with no state node; `msg-recv` and `msg-pending` on them, and `msg-send` on `stdin`, are a
  `PermissionError`. A `null` name takes a send and drops it (`{status "delivered"}`), gives nil
  to a receive and 0 to `msg-pending`; `msg-close` of it gives `#f`, and `msg-stats` gives
  `null #t`.
- A process with a binding can't be moved to another process yet. A sandboxed program's
  `spawn-opts` counts against its 64 processes, and its `spawn-isolated-opts` is a
  `PermissionError`.

#### Waiting

| Call | Result |
|---|---|
| `(sleep seconds)` | true, after at least `seconds`; a negative duration is an error |
| `(await f [seconds])` | an async call's value, or its exception raised; a channel future's message; any other value as it is, after one frame |
| `(await-all list)` | a list of each element's value, in order, once every future in it is done; the first failure in list order is raised |

- `await` with `seconds` raises `TimeoutError` when the future is not done by then. The work goes
  on, and the future can be awaited again. A negative timeout is a `ValueError`.
- A future made by another scheduler's program is a `RuntimeError`.
- Where a program cannot wait (a generator's body, `init:`), `await` waits in place, blocking.

#### Processes

| Call | Result |
|---|---|
| `(spawn source [name [priority]])` | the pid of a new process running program text `source`, in the same scope, with the same verbs |
| `(spawn-isolated source [name [priority [args]]])` | the pid of a new process running `source` in the same scope, with the same verbs, its own copy of `args` bound as `args`, and nothing else of its parent's |
| `(fork)` | the child's pid in the parent, 0 in the child |
| `(self-pid)`, `(self-uid)` | the program's pid; its user id |
| `(kill pid)`, `(pause pid)`, `(resume pid)` | true when done or requested; false for a pid the program cannot reach |
| `(ps)` | a list of `{pid name status priority uid steps scope owner}`: its own execution group's processes in pid order, then those in its document's other groups, in pid order |
| `(inspect pid)` | a dict of the process's status, budgets and use, or nil |
| `(set-priority [pid] p)` | true when applied, or requested for a process in another execution group; false for a pid the program cannot see |
| `(get-priority [pid])` | `{base effective floor policy}`, or nil |
| `(snapshot pid [end])` | the process's snapshot, as bytes, taken between its steps; with a true `end`, the process is killed there, once the snapshot is taken, with the exit error `"moved"`; nil for a pid the program cannot see |
| `(restore snap [name])` | the pid of a new process, the program's child, that goes on from where the snapshot was taken |

- A program sees and controls only its document's processes, its mounts' included.
- A document's processes are named for what runs them: `action` and the start of its program,
  `on_tick` (`on_key`, `on_pointer`, `on_signal`), `init`, or what `spawn` named.
  `owner` is the document's owner tag (`"ari#<n>:<prefix>"`), which every process it starts
  keeps.
- A child of `spawn`, `spawn-isolated` or `fork` has each of its parent's caps as its own, counted
  from nothing: steps, time, step time, memory, messages and message bytes. So a program does not
  leave its caps (§7.5) by starting another. Neither `spawn` takes a cap.
- `spawn-isolated`'s `args` is copied as `state-data-set` copies a value, except that an
  instance of a class is refused: a closure, a native function, a generator, a future, a lock
  form or an instance of a class (other than a built-in exception class), at any depth, is a
  `RuntimeError`, and no process starts. Without `args` the
  child has no `args` binding. Its frame budget is its own, outside its mount's. Where the
  host gives the document spawn groups ([ARIADNE.md](ARIADNE.md) 2.5) it runs in one of them,
  possibly on another thread, and has no document resources there (its `stream-open` and
  `raster-open` fail); elsewhere it runs beside its parent. The parent and the child exchange
  values only by messages and through the state tree.
- `fork` inside `with-lock` is a `LockError`. `fork` in a generator's body, or inside a native
  function's data job (a host's script slice calling it, say), is a `RuntimeError` with `reason`
  `"data-job"`. Neither makes a child.
- A priority is an int from -20 to 19; anything else is a `ValueError`. Raising a process past
  its floor or the caller's is a `PermissionError`.
- In another execution group, `kill`, `pause`, `resume`, `inspect` and `ps` reach the processes
  with the program's owner, and `set-priority` and `get-priority` only the live ones that also
  have its uid. `ps`, `inspect` and `get-priority` give the rows that group last published.
  `set-priority` raises for a raise past the floors those rows give; the group checks the change
  again when it applies it, and leaves the priority as it was, silently, when the process cannot
  take it.
- `snapshot` and `restore` move a process: `(restore (snapshot pid #t))` ends the process and
  starts it again, as the program's child, from where it was, and it ends as it would have, with
  the same result after the same number of steps. The program waits at `snapshot` while the
  scheduler takes it between the process's steps. A snapshot keeps the process's stack, variables, user classes
  and range loops; a wait on a channel or in a `sleep`, which the restored process waits again;
  its watches, signal handlers and pending signals; and what it has used. A process can't be
  taken, and goes on, `end` or not, when it is the program itself (`RuntimeError`, `reason`
  `"current"`), has an async call in flight (`"async call"`), holds a lock (`"holder"`) or waits
  for one (`"lock wait"`), has deep-data work in flight (`"data work"`), holds a value another
  process can reach, as a fork's child shares its parent's (`"shared"`), holds a generator other
  than a range or a host object (`"unwritable"`), has its stdin, stdout or stderr bound, waits on a
  channel with a capacity, a full policy, a `tee:` or an end, on one another channel's `tee:`
  copies to, or to send on a full one (`"channel flow"`), or when its snapshot is bigger than the
  program may allocate at once (`"too big"`). Each `RuntimeError` names the process as
  `pid`. A process of another user, or one outside the program's chroot, is a `PermissionError`
  (`reason` `"uid"`, `"scope"`), since its snapshot holds its values; a pid of another owner or
  execution group is nil.
- A snapshot carries a checksum and a seal, both made when it is taken, and `restore` checks both
  before it reads anything else; either refusal restores nothing. The checksum is SHA-256 over the
  snapshot's state (`snapshot_digest`, which the shell's moves check too): bytes that changed
  after the snapshot was taken are a `ValueError` (`reason` `"checksum"`, saying `checksum
  mismatch: sent sha256:..., got sha256:...`). The seal is an HMAC-SHA256 under the app's key,
  since anyone can make a checksum again: bytes the app did not seal, bytes edited with their
  checksum made again, and another app's are a `ValueError` (`reason` `"seal"`). The key is the
  app's own, made when it first seals, so a snapshot restores only in the app that took it, unless
  the host gives both apps one key (`set_snapshot_key`). The seal says the app made the bytes; it
  does not hide them.
- `(snapshot pid #t)` ends the process when the snapshot is taken, before any restore. A move that
  must keep its process when the restore is refused pauses it, takes the snapshot without `end`,
  restores, and then kills the source, or resumes it if the restore was refused.
- A restored process takes nothing from its snapshot that its restorer lacks. It is the
  restorer's child, with the restorer's user id, owner, stdin, stdout and stderr; it has the verbs
  a `spawn`ed child of the restorer has, so a function its snapshot's process had and those children lack is unbound;
  each of its budgets (`max_steps`, `max_time`, `max_step_time`, `max_memory`, `max_messages`,
  `max_message_bytes`, `max_alloc_bytes`) is the lower of the snapshot's and the restorer's; and
  its priority is clamped as a `spawn`ed child's is. It must have run at the restorer's chroot,
  and a channel it waits on must be one the restorer could wait on: otherwise the restore is a
  `PermissionError` (`reason` `"scope"`, `"channel"`), and nothing starts. Its pid is new, and pids
  held in its values are not changed.
- A sandboxed program sees only its scope's processes in its own execution group, and has at most 64
  live ones, restored ones included. Its `kill`, `pause`, `resume`, `set-priority`,
  `get-priority` and `snapshot` of another's process are a `PermissionError`, and of a pid its
  group does not have give false (nil for `get-priority` and `snapshot`), or a `PermissionError`
  where the host knows the pid is another's. It may `snapshot` and `restore`, and `has?` says so.
  Its `spawn-isolated` and `spawn-isolated-opts` are a `PermissionError`, and
  `(has? "spawn-isolated")` and `(has? "spawn-isolated-opts")` are false.

#### Time and budgets

| Call | Result |
|---|---|
| `(time-now)` | the wall clock: seconds since the Unix epoch, UTC, a float |
| `(time-elapsed)`, `(time-limit)` | the seconds the program has run, and its limit |
| `(step-count)` | the steps it has taken |
| `(budget-usage)` | `{steps read_steps eval_steps data_steps data_nodes read_time eval_time data_time async_calls async_steps async_time async_cpu_time}` |
| `(memory-usage)`, `(memory-limit)` | bytes, and the limit |
| `(message-count)`, `(message-limit)`, `(message-bytes)`, `(message-bytes-limit)` | messages and bytes sent, and the limits |
| `(cluster-id)`, `(node-id)` | the cluster's and the node's names |
| `(scheduler-stats)` | `{total running ready paused terminated killed failed steps}` |

A limit of 0 means none.

#### Locks

- `(with-lock key option… body…)`: runs the body while it holds a lock on `key`, and gives the
  body's value. It releases the lock however the body is left.
  - `key` is evaluated: a string, or a list of strings for several keys taken together. `@a.b`
    there, or in a `(list …)` there, is the path it names (§11.2, `(ref seg…)`). It is
    relative to the program's scope; a leading `/` makes it the application's, allowed where a
    `/` channel is. A key need not name a node.
  - The options, not evaluated: `:exclusive` (the default) or `:shared`; `:timeout seconds`;
    `:if-available`, which never waits; `:else e`, the value when `:if-available` did not take the
    lock; `:as name`, bound to `{key mode generation abandoned}`.
  - An empty key, a key holding `#`, or a bad option is a `ValueError`. A `/` key the policy does
    not allow is a `PermissionError`. A timeout is a `TimeoutError`; a wait that would deadlock is
    a `DeadlockError`; a lock that cannot be taken here is a `LockError`.
- `(locks-held)`: a list of `{key mode count generation}`, the program's holds, outermost first.
- `(lock-query [prefix])`: `{held waiting}` for the keys under the program's scope.

**Guide:** [STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §4, §6;
[STATE_EXEC_LOCKS.md](STATE_EXEC_LOCKS.md) §4.

### 11.7 Ariadne's verbs

These are the verbs libcvc's hosts register for documents' programs. They are action-lane verbs
(§11.1); none is on the read lane but `has?`. Each family says which hosts have it:

| Hosts | Which |
|---|---|
| **every runtime** | every Ariadne runtime: `cvc::ariadne::Runtime` binds it in each action program |
| **AppRuntime** | `ari`, `arix`, `arigl`, `ariglx` (a window, the browser build, `--terminal`), `arisrv --doc`, the cvcGL `AriRuntime`, pycvc's `ari.Host` |
| **network** | a host that turned the network on: `ari`, `arix`, `arigl`, `ariglx` given `--net`, `--net-allow`, `--net-policy`, `--credential-store`, `--credential-env`, `--e2ee-store`, `--oidc-issuer` or `--oidc-client`; `AriRuntime::enable_net`; pycvc's `enable_net_allow`; `arisrv --doc` and `arisrvx --doc` given `--net-allow` or `--net-policy`, for the server document's programs alone, never a client's |
| **streaming** | `arigl`, `ariglx` (a window, the browser build, `--terminal`), the `AriRuntime` hosts, `arisrv --doc` |
| **GL** | `arigl`, `ariglx` (a window, the browser build, `--terminal`), the `AriRuntime` hosts |
| **relay** | `ari` and `arix` running, snapshotting or testing; `arigl` and `ariglx` outside a conference, except `check` and `info` |
| **conference** | `arigl` and `ariglx` in a window, with `CVC_ARIADNE_RELAY` set, in a build with WebSockets or gRPC. Never `--terminal` |

A verb's **needs** column names what must hold for a call to succeed: a grant token (§11.9), the
host's network policy, or a sandbox grant. **sandbox-safe** marks a verb a sandboxed program has
without a grant (§11.1). An async verb's `-async` form is sandbox-safe, or granted, as its plain
form is.

#### `has?`

**Registered:** `bind_has` (`ariadne.cpp`); every runtime. **Lanes:** both, `init:` included.

`(has? name)`, `name` a string or a symbol: whether the program can use `name`, as §11.9 says.
Anything else is a `TypeError`. Sandbox-safe. **Guide:** §5.7.

#### Applications

**Registered:** `bind_mount_verbs` (`ariadne.cpp`); every runtime. A mounted document's
`app-open` and `app-info` are `bind_open_verbs`' (`ariadne.cpp`) instead. **Lanes:** action, not
`init:`.

These act on the document's `mounts:` slots (§4.4) and its `front:` (§8.4). The document's own
programs have each verb as the first table says, but `app-set-main-window`, which is a
`PermissionError` from them: they write the leaves themselves. A mounted document's programs have
`app-request-view` and `app-set-main-window` as that table says, and `app-open` and `app-info` as
the second table says; from them `app-close`, `app-view`, `app-put-back-main-window`, `app-focus`
and `app-signal` are a `PermissionError`.

| Verb | Arguments | Result | Errors | Needs |
|---|---|---|---|---|
| `app-open` | uri [as [args]] | the mount id | no `mounts:` slot (`RuntimeError`); `as` not an id (`ValueError`); `args` not a dict | sandbox-safe |
| `app-close` | as | true when the entry existed | no slot | sandbox-safe |
| `app-info` | uri | `{ok uri name description icons}`, `icons` a list of `{src size}`; `{ok: false, error}` when it cannot be read | | sandbox-safe |
| `app-request-view` | `"main"` or `"window"` | `"granted"`, `"asked"` or `"refused"`; a grant puts it in front, with the focus only as §6.1 rule 2 allows | | `request.main_view` for `"main"`, from a mount; sandbox-safe |
| `app-view` | as, `"main"` or `"window"` | true; at the next drain the application takes the focus, on the main view for `"main"` and in its windows for `"window"` (§6.1, rules 1 and 4) | no `front:` key; `"main"` for an application with neither a scene nor a main canvas, for one with no main canvas on a host without `gl.scene`, and for one with a main canvas on a host without `ui.color` (`RuntimeError`) | sandbox-safe |
| `app-set-main-window` | [look] | `"granted"`, `"asked"` or `"refused"` | `look` not a dict (`TypeError`) | `request.main_window`, from a mount; sandbox-safe |
| `app-put-back-main-window` | none | true when an application's change was put back | | sandbox-safe |
| `app-focus` | as, `""` for none | true; at the next drain the application takes the focus and its open windows come forward (§6.1, rule 1); `""` gives the main view the focus with no application. While a modal prompt shows, the windows come forward behind it and the focus moves when it closes, unless the application owns the top modal window, which then takes the focus (§6.1, rule 5) | `as` not an id | |
| `app-signal` | as name | true | empty `name`; `as` not an id | the target's `delegate.signals`; without it the signal is dropped |

- `app-request-view` from the document's own program is `"granted"` and does nothing; `"window"`
  is always `"granted"`.
- `app-set-main-window` asks to change what the outermost document's `main_window:` (§8.4) shows.
  `look` is a dict of that block's leaves, by their dotted names (`show`, `image.src`, `color`); a
  leaf it leaves out keeps the user's value. Without `look`, or with an empty one, it asks for
  nothing and gives what a request would get now.
  - It is `"refused"`, with nothing shown and the reason warned once in the application's scope,
    when the application does not hold the token; when `main_window:` has no `bind:`; when the leaf
    `change` is `never`, or the user has said no; when `look` names `override`, a canvas (`show` as
    `canvas`, or a `canvas.*` leaf: a canvas's list is the application's state, which a look
    outlives, and an application shows its canvas by being in front), a key that is no leaf or a
    value that does not parse; and when it names a source the application could not read itself, or
    a credential its principal does not hold for that source.
  - It is `"granted"` when `change` is `always` or the user has said yes, and is written at a later
    frame, at most one change a second for an application, the latest.
  - Otherwise it is `"asked"`: in a dialog at once when the application had input within the last
    second, else in a notice whose click opens it. A later request replaces the one waiting.
  - The change is written under the `bind:` key, with the application's name in `set_by` and what
    was there in `previous.*`, which `app-put-back-main-window` writes back.
- `app-info` of an `http(s)` URI gives `ok: false`.

From a mounted document's program, `app-open` and `app-info` ask the shell: the nearest document
around the mount that has a `mounts:` slot. Both are async (§11.1) and need `request.open`, which
a mount holds only while there is such a document (§11.9); without it each is a
`PermissionError`.

| Verb | Arguments | Result | Needs |
|---|---|---|---|
| `app-open` (async) | uri [opts] | `{opened kind error front}` | `request.open`; sandbox-safe |
| `app-info` (async) | uri | `{ok kind name description icons origin pinned publisher signature size error}` | `request.open`; sandbox-safe |

- `kind` is `ari`, `aria` or `other`: a link's media type, then its extension; a local document's
  extension.
- `app-open` writes an entry in the first `mounts:` slot of that document, with `requested_by`,
  the requesting application's name, and `from`, the text of `opts`'s `"from"`. When the slot
  already has an entry for the same URI, it writes none, and `opened` is still true. The entry
  then opens through that slot's `allow:`, `opening:` and sheet (§4.4). Nothing opens for `other`,
  or on an error.
- When that entry's application is running, the shell brings it to the front, as its *Bring to
  front* does: the focus goes to it (its keys, when it holds `delegate.keys`), and its open
  windows are raised. `front` is true only when they were. While a sheet or prompt is showing
  (the opening sheet, an ask, a §5.32 dialog or modal window), they are raised behind it and the
  focus does not move, on a host that raises a window without the focus (ImGui, FTXUI). A host
  that cannot (tvision) raises nothing then. When nothing was raised, `front` is false and `error`
  says why ("not raised: ..."): a sheet or prompt on such a host, none of its windows open, or a
  host with no windows. `front` is false too for a new entry (the shell raises nothing for it; it
  opens as any entry does), for an entry whose application is not running, and on any other
  error. Only the first slot's entries are matched, so a request raises nothing outside it.
  Before libcvc had `front`, the result had no such key.
- `app-open` is taken only within a second of the requesting application's own input (a click, a
  key, or a link in its window), counted to the call. Otherwise its result has `opened` and
  `front` false and an `error` saying it was dropped, and nothing is raised.
- `app-info` reads the document's `meta:` without running any of it; a link's is read once it is
  fetched.
- A URI that is not a link must be one the requesting application may read itself, and a
  relative one resolves against its own document. Any other, and any failure, is reported in
  `error`, not raised.

**Guide:** §6.8, §5.31.

#### Notifications

**Registered:** `bind_notify_verbs` (`ariadne.cpp`); every runtime. **Lanes:** action, not
`init:`.

| Verb | Arguments | Result | Needs |
|---|---|---|---|
| `notify` | text [level [on]] | the entry's id, an int | sandbox-safe |
| `notify-read`, `notify-clear` | id | true when there was such an entry, which is marked read or dropped | |
| `notify-read-all` | none | true; every entry is marked read | |
| `notify-status` | none | `{count unread worst rev}` | |
| `notify-list` | [n] | the newest `n` entries (all), newest first, each `{id text level source time read repeat}` | |
| `notify-clear-all` | none | how many of the scope's own entries, and its mounts', it dropped | sandbox-safe |

- `level` is `info` (the default), `warn` or `error`. `on` is a program run in the poster's scope
  when the entry is clicked.
- Text, level and `on` are strings; an id is a number. Anything else is a `TypeError`.
- The feed is the application's: `notify-read`, `notify-clear`, `notify-read-all`,
  `notify-status` and `notify-list` reach every document's entries.

**Guide:** §5.24.

#### Window and clipboard

**Registered:** `bind_backend_verbs` (`ariadne.cpp`); every runtime. **Lanes:** action, not
`init:`.

| Verb | Arguments | Result |
|---|---|---|
| `clipboard-set` | text | true when the clipboard took it |
| `fullscreen` | [on] | whether the window now covers the screen; false where there is no window |

- `clipboard-set` is bound only where the backend has a clipboard.

**Guide:** §10.7.

#### Files

**Registered:** `bind_file_verbs` (`ariadne.cpp`); every runtime with a backend. **Lanes:**
action, not `init:`.

| Verb | Arguments | Result | Errors |
|---|---|---|---|
| `file-pick` (async) | [`{accept multiple title dir}`] | a list of `{handle name size type}`; `()` when the user cancels | a picker already open; 256 handles held; no window |
| `file-dialog` (async) | [`{accept multiple title dir}`] | as `file-pick`'s, from the Runtime's own file dialog within the document's file access | bad options; 256 handles held; no window; a sandboxed document with no files of its own |
| `message-box` (async) | text [`{title kind buttons input password}`] | the label of the button pressed; `""` for the box's close button | bad arguments; no window |
| `file-info` | handle | `{handle name size type}`, or nil | |
| `file-forget` | handle | true when the handle was held, which it drops | |
| `save-url` (async) | url [`{name mime auth}`] | `{ok cancelled name size error}` | bad arguments; the document gone |

- A handle names one picked file, for the document that picked it. `http-upload` sends one, and
  `data-open` reads one into a dataset.
- `file-dialog` and `message-box` open one of the Runtime's dialogs (§5.32 of the guide): modal,
  stacked over any open before, closed unanswered when the program is killed. `message-box`'s
  `input` is a key in the program's scope, which its text field edits as the user types.
- `save-url` fetches as the calling document, under its network policy. A failed save is
  reported in the result, not raised.

**Guide:** §10.8, §5.29, §5.32.

#### Programs

**Registered:** `bind_proc_verbs` (`proc_host.cpp`), where the host's `--proc-*` flags allow a
program (`enable_proc`); `ari`, `arigl` and `cvc exec`. The outermost local document, with every
line; a local mount that holds `proc.run`, with the lines its grant covers (§4.4, *Grants*).
**Lanes:** action, not `init:`.

| Verb | Arguments | Result | Errors |
|---|---|---|---|
| `proc-run` (async) | program [args [`{stdin timeout env cwd binary}`]] | `{code stdout stderr truncated signal timed_out ms}` | `TypeError`, `ValueError`: args not a list of strings, past 256 or 32 KiB, a NUL, a bad option; `PermissionError`: no line allows it (in a mount, none its grant covers), a `cwd` or `{path}` outside the working folder; `RuntimeError`: past `--proc-max-live` or `--proc-rate`, or it did not start |

- `(has? "proc-run")` is whether the host allows programs, and in a mount whether it holds
  `proc.run` too; `(has? "proc.any")` whether it passed `--proc-allow-any`, and false in a mount.
- `code` is nil when a signal ended the program; `signal` names it.

**Guide:** §10.11.

#### Data

**Registered:** `AppRuntime::ensure_intrinsics` (`app_runtime.cpp`, implemented in `data.cpp`);
AppRuntime. **Lanes:** action and `init:`.

The verbs act on datasets (§8.3, `data:`) at `data.<name>` in the calling program's scope
(§7.3). `name` is one path segment: empty or holding a `.` is a `ValueError`. After the document
has stopped a call is a `RuntimeError`.

| Verb | Arguments | Result |
|---|---|---|
| `data-load` | name uri [as [path]] | the dataset's path; it loads in the background, and a failure shows in its status. For a sandboxed caller, a URI it may not read or a format not among the sandbox's formats (§11.1) is a `PermissionError` |
| `data-generate` | name generator [params] | the dataset's path; `params` is JSON text, `{}` by default; a sandboxed caller's request is its own dataset, never a local caller's, and the files its generator makes are not checked against the sandbox's formats (§11.1) |
| `data-open` | name file [as] | the dataset's path; `file` is a `file-dialog` or `file-pick` handle, or the dict they return; it is read in the background, its `uri` `picked:N/<name>`. A handle the app does not hold is a `ValueError`; a format not among the sandbox's formats (§11.1), for a sandboxed caller, a `PermissionError` |
| `data-reload` | name | the dataset's path, or `""` when `name` names none |
| `data-put` | name item value | the dataset's path; `value` is a data object stored as `item` |
| `data-new` | name | the dataset's path: a new, empty dataset held in memory, `ready` at once with `rev` 1, which nothing reloads |
| `data-close` | name | `#t`, with `data.<name>` gone (and the store's node, for one `data-new` made or a picked file no other entry names); `#f` when `name` named none |
| `data-save` | path file [as] | true; nothing at `path`, no encoder or a failed write is a `RuntimeError`; for a sandboxed caller, a `file` outside its own directory a `PermissionError` |
| `data-save-files` | name target [exports] | where it wrote; for a sandboxed caller, a `target` outside its own directory is a `PermissionError` |
| `data-status` | name | the dataset's status text, `""` when unknown |
| `data-files` | name | a list of the dataset's file paths |
| `data-file` | name path | one file's contents as bytes, or nil |

- `data-load`, `data-generate`, `data-save` and `data-save-files` resolve a relative path
  against the directory of the calling program's document (§4.4): for a mounted document's
  programs, its own. Two `data-generate`
  calls with the same generator and params share one dataset only from the same directory.
- A granted `data-generate` runs for a sandboxed caller as for a local document: the generator
  runs in the reader's own process, reads the files its `params` name and has no bound on its
  work. Granting it trusts every registered generator that far. For a caller in a process of its
  own, a `mesh` or `sdf` generator's mesh file is parsed in that process (§4.4).
- `data-put`'s `item` is one word and not one of the store's own keys; otherwise a `ValueError`.
- `data-save-files` from a document that is not local is a `RuntimeError`.

**Guide:** §5.17.

#### `quit`

**Registered:** `AppRuntime::register_quit` (`app_runtime.cpp`); `ari`, `arix`, `arigl`, `ariglx`,
`arisrv --doc`, pycvc's `ari.Host`, and an `AriRuntime` host that calls it. **Lanes:** action and
`init:`.

`(quit [code])` asks the host to end, with exit code `code`, 0 to 255 (0 by default), and gives
nil. A code that is not an int is a `TypeError`; out of range, a `ValueError`. The first request's
code stands. The same hosts handle the bare name `quit` (§11.8). **Guide:** §13.

#### Network

**Registered:** `register_net_intrinsics` (`net_intrinsics.cpp`), from `enable_net`
(`net_host.cpp`); network hosts. `http-get`, `http-request` and `http-upload` need a host with an
HTTP client; the `ws-*` verbs, one with WebSockets; the `net-auth-*` verbs, a credential store,
which a network host always has; the socket verbs (`net-connect` to `net-open?`,
`net_socket_intrinsics.cpp`), a native host: a browser has none. **Lanes:** action, and `init:`, where the async verbs block.

| Verb | Arguments | Result | Needs |
|---|---|---|---|
| `http-get` (async) | url [opts] | `{ok status body url headers header_map content_type captured error}`; `body` is bytes | the URL's origin allowed; sandbox-safe |
| `http-request` (async) | method url [opts] | the same | the same |
| `fetch` (async) | uri [base] | `{ok body url error}` | for http(s), the origin allowed; sandbox-safe |
| `http-upload` (async) | url file [opts] | the reply's keys, and `done offset size` | the origin allowed |
| `ws-open` (async) | url [opts] | `{ok handle url error}` | the URL's `http(s)` twin allowed; sandbox-safe |
| `ws-recv` (async) | handle [seconds] | `{type data code}`, `type` one of `text`, `binary`, `close`, `error`; nil when none came in `seconds` (30) | the handle's owner; sandbox-safe |
| `ws-poll` | handle | the next event, or nil; never waits | the same |
| `ws-send` | handle message | true; a string goes as it is, a list or dict as JSON | the same |
| `ws-close` | handle [code] | true when it was open | sandbox-safe |
| `ws-open?` | handle | a bool | sandbox-safe |
| `net-connect` | url [opts] | a handle string at once (`"tcp:3"`); it connects in the background | the origin allowed (below) |
| `net-poll` | handle [max] | a list of the socket's events in, at most `max` (0, all); never waits | the handle's owner |
| `net-recv` (async) | handle [seconds] | the events in, waiting up to `seconds` (30) for one; an empty list when none came | the same |
| `net-send` | handle data | true; `data` is bytes, or a string sent as UTF-8; an error once closed | the same |
| `net-set-framing` | handle framing | true; the framing from the next byte not yet split | the same |
| `net-close` | handle [flush] | true when it was open; forgets the handle | the same |
| `net-status` | handle | `{state url peer local tls_version tls_peer_keyprint sent received unread reason message}`, or nil | the same |
| `net-open?` | handle | whether it is connected and not closed | the same |
| `net-allowed?` | url | whether the program may reach the URL's origin | sandbox-safe |
| `net-auth-has?` | name [url] | whether the store holds credential `name`, for `url`'s origin when given | sandbox-safe |
| `net-auth-forget` | name | true when it dropped the credential | sandbox-safe |
| `net-auth-clear` | none | true; drops every credential | sandbox-safe |
| `open-url` | url | true when the user's browser opened it; false where there is none, and the host shows the URL | the origin allowed |

- An http(s) URL's origin is allowed by its own `allow` line, or, for https, by `allow
  https://*`, which reaches public addresses only: each address the host resolves to is checked
  as the host connects there, at every redirect hop too, and a request with `auth` or
  `capture_auth` needs the origin's own line. `net-allowed?` answers for the wildcard too. In a
  browser the wildcard admits nothing.
- `max_bytes` (an int, 1 or more, at most the host's 64 MiB) caps a reply's body as the document
  gets it, decoded (natively the host asks for and decodes gzip and deflate): past it the reply
  has `ok` `#f`, an `error` saying so, its `status` and headers, and no `body`. A `Content-Length`
  past it is refused before the body is read. `http-get`, `http-request`, and `http-upload`'s
  reply.
- `opts` for the http verbs: `query` (a dict), `headers` (a dict, or a list of `"Name: value"`),
  `body` (a string or bytes), `form` (a dict), `auth` (a credential's name), `capture_auth`.
  `body` and `form` together, an option of the wrong type, or `auth` with an `Authorization`
  header is an error. Unknown keys are ignored.
- The socket verbs' `url` is `tcp://host:port` or `tcps://host:port` (TLS). Their `opts`:
  `framing` (`"raw"`, `{"delimiter" "|"}` or `{"length" 2}`), `max_frame` (1 to 16 MiB, 65536),
  `timeout` (seconds to connect, 10), and for `tcps://` `tls`: `{sni pin verify ca}`, `verify`
  one of `system` (the default), `ca_file` (`ca`'s roots) or `none`, `pin` a keyprint the
  server's certificate must have besides. An event is `{type "connected" info}`,
  `{type "frames" data}` (a list of bytes) or `{type "closed" reason message}`, the last. The
  origin needs its own `allow` line or its scheme's wildcard (`tcp://*`, `tcps://*`), and each
  address it resolves to is checked before it is reached: a wildcard or a named host reaches
  public addresses only, any other address only a line naming that address and port. At most 64
  sockets an app. Not sandbox-safe.
- `http-upload`'s `file` is a `file-pick` handle. Its options: `query`, `headers`, `auth`,
  `method`, `as` (`multipart`, `body` or `chunks`), `field`, `filename`, `content_type`, `form`,
  `chunk_size`, `offset`, `offset_header`, `content_range`, `status_url`, `retries` (0 to 10),
  `timeout` (1 to 3600 s; 300 when left out), `progress` (a state path). An unknown option is an
  error.
- `ws-open`'s options: `query`, `headers`, `auth`, `timeout` (seconds, 15 by default),
  `protocols`, `auth_protocol`. A program holds at most 64 sockets open.
- A request the policy refuses, or that fails to send, is a reply with `ok` false, not an error.
  `open-url` to an origin not allowed is an error, and so is a second call within a second.
- A mounted document reaches its own origin, when it has one, and the origins it is granted with
  `net.origin` (§11.9).
- With the network turned off, a verb bound earlier is an error.

**Guide:** §10.2, §10.3, §10.4, §10.5 (*WebSockets*), §10.6, §10.8 (*http-upload*).

#### Sign-in

**Registered:** `enable_oidc` (`oidc_host.cpp`), from `enable_net`; network hosts with an HTTP
client. **Lanes:** action.

| Verb | Arguments | Result |
|---|---|---|
| `oidc-sign-in` | opts | `"started"` or `"in_progress"`; progress goes to state (`oidc.<credential>` by default) |
| `oidc-cancel` | name | whether a sign-in was cancelled |
| `oidc-sign-out` | name [opts] | `"sent"` or `"no"` |
| `oidc-status` | name | `{phase signed_in credential flow issuer error error_description user_code verification_uri verification_uri_complete code_expires_at interval browser_url browser_opened expires_at has_refresh claims}` |

- `oidc-sign-in`'s options: `issuer`, `client_id`, `client_secret`, `scopes` or `scope`,
  `params`, `credential`, `flow` (`auto`, `loopback`, `redirect`, `device`), `interactive`,
  `status`, `redirect_uri`, `redirect_path`, `port`, `timeout`. A missing `credential`, `issuer`
  or `client_id`, an unknown option, or an issuer the policy does not allow is an error.
- `oidc-sign-out`'s options: `revoke` (true), `end_session` (false), `post_logout_redirect_uri`.
- On success the token is stored as credential `name`, which `http-get`'s `auth` then names.

**Guide:** §10.5 (*Signing in*).

#### End-to-end encryption

**Registered:** `register_e2ee_intrinsics` (`e2ee_intrinsics.cpp`), from `enable_e2ee` or a shell
application's `e2ee_store`; a host given `--e2ee-store`. `e2ee-status` is there once a store was
asked for; the rest only when one opened. **Lanes:** action.

| Verb | Arguments | Result |
|---|---|---|
| `e2ee-status` | none | `{ok persistent error}` |
| `e2ee-identity` | handle | `{identity_key_ed25519 identity_key_x25519 registration_id fingerprint one_time_prekeys publish}`, or nil |
| `e2ee-create` | handle [n] | the same dict, with `n` (20) one-time prekeys; an identity that exists is an error |
| `e2ee-prekeys` | handle n | `{one_time_prekeys}`, `n` new ones (1 to 1000) |
| `e2ee-forget` | handle | whether there was an identity, which it drops |
| `e2ee-session?` | handle conversation | a bool |
| `e2ee-seal` | handle conversation peer text [bundle] | `{ok need_bundle error body}` |
| `e2ee-seal-group` | handle conversation text members | `{ok need_bundles error body}` |
| `e2ee-sent` | handle message-id text | true |
| `e2ee-open` | handle conversation message | `{ok status text attachments error}` |
| `e2ee-fingerprint` | key | the key's fingerprint, a string |
| `e2ee-backup` (async) | handle passphrase | `{ok error body}` |
| `e2ee-restore` (async) | handle blob passphrase | `{ok error identity}` |

A seal or open that fails is reported in the result; a misused verb is an error.
**Guide:** §10.8 (*End-to-end encrypted DMs*).

#### Streams and rasters

**Registered:** `register_stream_intrinsics` (`stream_intrinsics.cpp`); streaming hosts.
**Lanes:** action.

A stream carries frames from a producer to its subscribers, under `<scope>.streams.<id>`. A
handle is the dict the open gave, or its `token`. Failures come back as `{ok: false, error}`,
not raised.

| Verb | Arguments | Result | Needs |
|---|---|---|---|
| `stream-open` | `{id codec w h bytes rate ch frames_per_chunk subscriber_depth expected_subscribers heartbeat_hz}` | `{ok id token seq_channel evt_channel}` | |
| `stream-info` | handle | `{ok live id token seq_channel evt_channel published subscribers}` | |
| `stream-close` | handle | `{ok}` | |
| `raster-open` | `{id w h [key_every] [subscribers] [mirror]}` | `{ok id token mirror w h}`; one already open is given as it is | sandbox-safe |
| `raster-fill` | handle [x y w h] [r g b a] | true | sandbox-safe |
| `raster-grid` | handle [x y w h] values [`{colormap lo hi alpha}`] | true | sandbox-safe |
| `raster-paint` | handle picture [x y] [`{over}`] | `{ok w h}`, the picture's size | sandbox-safe |
| `raster-publish` | handle | the frame's number, 0 when nothing was painted | sandbox-safe |
| `raster-key` | handle | the key frame's number | sandbox-safe |
| `raster-close` | handle | `{ok}` | sandbox-safe |

- `codec` is `rgba8` (the default), `rgb8`, `graya8`, `gray8`, `mjpeg`, `jpeg` or `f32`. A pixel
  codec needs `w` and `h` (1 to 65536); `f32` takes `rate` (48000), `ch` (1) and
  `frames_per_chunk` (1024). A value out of range or an unknown codec fails the open.
- A raster's `subscribers` is 1 to 64 (4); a key frame comes every `key_every` frames (30).
- `raster-paint`'s picture is an encoded picture's bytes (or a string holding them): a PNG or a
  JPEG by its signature, refused past 8192 pixels a side, 40 million in all or 64 MiB. It is painted with its top-left at x y (0 0), clipped to the raster; `over` puts each
  pixel over the raster's by its alpha instead of replacing it. One that does not decode paints
  nothing.

**Guide:** [STREAMING.md](STREAMING.md).

#### Media and GL streams

**Registered:** `register_streaming` (`src/cvcGL/ariadne/bundles.cpp`): `media_verbs.cpp` and
`stream_verbs.cpp`. The media verbs: `arigl` and `ariglx` (a window, `--terminal`), and an
`AriRuntime` host once it streams. `gl-bind-stream`: GL hosts. **Lanes:** action.

| Verb | Arguments | Result |
|---|---|---|
| `stream-capture-camera` | token [`{device w h hz synthetic jpeg quality link}`] | `{ok token synthetic hz link}` |
| `stream-capture-audio` | token [`{rate ch frames device link}`, or a graph of `tone`, `gain`, `mix`] | `{ok token device rate ch frames link}` |
| `stream-play-audio` | token [`{rate ch device}`] | `{ok token playing}` |
| `stream-set-muted` | token on [`{link}`] | `{ok token muted link}` |
| `gl-bind-stream` | node-id token | `{ok node token}` |

- `token` names a stream this document opened with `stream-open`. Failures come back as
  `{ok: false, error}`.
- Without `device` the camera is a synthetic test pattern. `hz` is the rate frames are taken at:
  without it, the camera's own, and 30 for the test pattern. `quality` is 1 to 100.
- `gl-bind-stream` shows the stream on a scene node; it needs the GL renderer's sink, so it fails
  on `--terminal`.
- `link` names a relay link this document holds (*Relay links*): a handle its `relay-open`
  returned, or `"relay"`, its `relay:` block's link. In `stream-capture-audio`'s dict it stands
  beside a graph's top key. The result's `link` is the one named, `""` for none.
- Nothing is sent on a relay link without `link`.
- A capture with `link` is sent on the link as this member's camera, or its mic. A link sends one
  of each: a later capture sent as the camera, or as the mic, replaces the one sent before.
- `stream-set-muted` with `link` mutes on the link too: a muted camera sends no frames, and this
  member's `video.off` is set in the link's room; a muted mic sends no chunks.
- A `link` the calling scope does not hold, a stream with no room for another subscriber, or, for
  `stream-set-muted`, a stream the link does not send gives `{ok: false, error}`: then the capture
  does not start, or nothing is muted. Each link a stream is sent on, and arigl's conference when
  it sends it, is one subscriber: open the stream with `expected_subscribers` counting them, and a
  mic with `subscriber_depth` 8.
- `"relay"` names the `relay:` block's link only for the scope that holds it alone: the document,
  once its join has begun, or a mounted application whose connection no other application shares.
- A link takes in the relay's media from the first time a verb's `link`, or a `stream_view`'s
  `link:` (§10.4), names it; until then the relay's media for it is dropped. From then on its
  members' voices play through the application's one audio output, with every other link's and
  arigl's conference's, and each member's camera is a stream.
- Its state is under the link's, `relays.<H>`, or `relay` for `"relay"`, in the scope:
  - `media.<pid>.camera`: the stream token of that member's camera, for a `stream_view`;
  - `media.<pid>.talking`: `"1"` while that member talks, this one included, else `"0"`;
  - `media.<pid>.jb.*` and `audio.*`: its voices' jitter buffers;
  - `publish.camera` and `publish.mic`: the stream tokens it sends, `""` for none.

  A document sets `peer.<pid>.vol` there, a gain (1 when unset; a negative one is 0), and
  `peer.<pid>.muted` (`"1"` or `"true"` mutes), for this host's own mix of a member that has sent
  it media.
- When a capture's stream closes, or is opened again, the link stops sending it: its
  `publish.<kind>` becomes `""`, and a camera shows as off (`video.off`). Only a capture that names
  the link sends it again. When the link closes it sends nothing more, its members' voices leave
  the mix, and its `media`, `publish` and `audio` go.

**Guide:** §9.8.11.

#### Rooms and chat

**Registered:** `register_room_intrinsics` (`conference/room_intrinsics.cpp`), from
`register_conference` and `attach_relay`; relay hosts and conference hosts. **Lanes:** action.

A handle is the dict `room-join` gives, or its `token`, held by this document, or a relay link's
handle (*Relay links*). The room's state is under `conf.rooms.<room>`. Failures come back as
`{ok: false, error}`, not raised.

| Verb | Arguments | Result |
|---|---|---|
| `room-join` | endpoint room [`{name}`] | `{ok room pid token endpoint}` |
| `room-leave` | handle | `{ok: true}`; `{ok: false}` for a handle not held |
| `room-roster` | room [kind [limit]] | a list of `{pid name bridged video_off talking video rtt_ms in_kbps out_kbps ping down up}`; a bridged user has no `talking`, and adds `via uid detail` |
| `room-bridged-count`, `room-bridged-rev` | room | an int |
| `room-set-intent` | handle mx my mz [yaw [jump]] | `{ok}` |
| `room-drive` | handle entity (0 gets out) | `{ok seq}` |
| `room-driving` | handle | `{driving seq ok why}` |
| `room-archetypes` | room | a list of archetype ids |
| `room-set-archetype` | handle id (`""` the first) | `{ok}` |
| `room-archetype` | handle | `{archetype vehicle ok why}` |
| `room-avatar-options` | room kind (`color` or `accessory`) | a list of labels |
| `room-avatar` | handle | `{color accessory stamina}` |
| `room-set-avatar` | handle color accessory | `{ok}` |
| `chat-post` | handle text [to] | `{ok}`; `to` is a peer, `""` the room |
| `chat-info` | handle [channel] | `{available rev count oldest newest head first more loading error}` |
| `chat-messages` | handle [channel [after]] | a list of `{seq from name text t clock mine via}`, oldest first |
| `chat-rev` | handle | an int |
| `chat-more` | handle [channel] | `{ok loading more}` |
| `chat-conversations` | handle | a list of `{peer name head present}` |

- A `room` argument is a handle or a room id. `room-roster`'s `kind` is `participants` (the
  default), `bridged` or `all`.
- In `room-roster`'s entries, `bridged` and `video_off` are `"1"` or `"0"`. A participant's
  `talking` is `"1"` while its own client says it talks (the room's
  `participants.<pid>.voice.talking`, which a document cannot read itself), else `"0"`.
- `chat-post`'s text is UTF-8 and at most 2000 bytes; without a relay it fails.

libcvc also has two verbs that no shipped host registers, `room-publish` and `room-subscribe`
(`register_room_media_intrinsics`, `conference/room_media_intrinsics.cpp`). A host MAY register
them.

**Guide:** §5.16.

#### Byte streams

**Registered:** `register_room_stream_intrinsics` (`conference/room_streams.cpp`), from
`register_room_intrinsics` and `attach_relay`; relay hosts and conference hosts. **Lanes:**
action, and `init:`, where the async verbs block.

A stream carries bytes one way, from the participant that opens it to one other participant of
its room, through the relay both have joined. The receiver grants credit, and the opener sends no
more than it was granted. A handle `H` is a string: `rs:` and the stream's id in 32 hex digits,
the same at both ends. The verbs use the relay the calling program's document joined (§8.6,
`relay:`), or else the host's.

| Verb | Arguments | Result |
|---|---|---|
| `room-stream-open` (async) | pid [meta [`{tag max_chunk retry}`]] | the handle, once the receiver accepts |
| `room-stream-send` | H data | how many bytes of `data` (bytes, or a string's UTF-8) it took; 0 when it has no credit, is not open yet or has ended |
| `room-stream-writable` (async) | H [seconds] | true once `H` has credit; false once it has ended, or after `seconds` (0 or none: no deadline) |
| `room-stream-close` | H [code [reason]] | true when `H` was open; false when it had ended or is not this host's |
| `on-room-stream` | f | `(f H from-pid meta)` for the oldest stream offered to this host; nil when none waits |
| `room-stream-accept` | H [window] | true |
| `room-stream-read` (async) | H [max] | the bytes that came, at most `max` (0 or none: all), once some have; nil after a `done` end |
| `on-room-stream-data` | H f | `(f H bytes)` with all the bytes waiting; `(f H nil)` once, at a `done` end; else nil |
| `room-stream-file-send` (async) | H file offset length | how many bytes it sent |
| `room-stream-status` | H | `{handle peer role state code reason sent received credit waiting window unsent tag e2ee}`, or nil |
| `room-stream-fingerprint` | H | 40 hex digits in groups of 5, or nil |
| `room-stream-list` | none | the status of each stream this host holds, in the order of their handles |

- **Opening.** `meta` is data: nil, a boolean, a number, a string, bytes, a symbol, or a list or
  dict of them, nested at most 64 deep; a function or a host value is a `TypeError`. The
  receiver's `f` gets it as it was. The options: `tag`, a string the relay's program reads (§8.6,
  `server:`); `max_chunk`, the largest frame this end sends, at most 16 MiB (64 KiB when 0 or left
  out); `retry`, false to send the open only once. Any other key is a `ValueError`, and so is an
  empty `pid`.
- The open carries `tag`, and on a plain stream `meta`, in at most 4096 bytes. An encrypted
  stream's `meta` goes as its first message instead: it takes at most 4096 bytes, and `max_chunk`
  must hold it and 41 bytes more. Past either is a `ValueError`.
- An open the relay answers `refused` as it comes is sent once more, 300 ms later, unless `retry`
  is false. The receiver's refusal is final, and so is the relay's for want of a first credit.
- **Accepting.** `window` is the credit first granted: 1 MiB when 0 or left out, and at least 1024
  bytes on an encrypted stream. The receiver grants more as reads take bytes, once a quarter of
  the window has been read or all that came. An offer not accepted in 30 s is refused: by the
  relay, or on an encrypted stream by the receiver, counted from its handshake. A host holds at
  most 32 offers waiting; one more is refused with `limit`.
- **Closing.** `code` is `done`, `refused`, `flow`, `gone`, `limit` or `error`; another is a
  `ValueError`. The opener's default is `done`, sent after its data. A receiver's is `refused`
  while the stream is offered and `done` once it is accepted. `reason` reaches the other end cut
  to 200 bytes.
- **Ends.** `room-stream-read` and `on-room-stream-data` raise at any end but the opener's `done`,
  each time they are called. On an encrypted stream a `done` that comes without the opener's last
  message is an `error` end. When the host leaves its relay, every stream ends `gone`.
- **Status.** `role` is `opener` or `receiver`; `state` is `opening`, `offered`, `open` or
  `ended`. `credit` is what the opener may send now, or what the receiver granted and has not
  received; `waiting` is what came and was not read; `unsent` is what the host's transport holds
  unwritten, for all its streams. An ended stream keeps its status until 64 more have ended on the
  host.
- **End to end.** A host with a device key for its relay encrypts each stream it opens, and
  refuses an offer that is not encrypted. A host without one opens plain streams, and refuses an
  encrypted offer. Each end checks the other's handshake against the device key the relay
  publishes at `conf.rooms.<room>.participants.<pid>.device.key`, waiting up to 5 s for it; a key
  that does not match, or none, ends the stream with `error`. `meta` and the data are encrypted,
  and `tag` is not; on an encrypted stream both ends sign `tag`. The fingerprint is the same at
  both ends only when no relay sits between their devices. It is nil for a plain stream, and
  before the handshake is done.
- **Files.** `room-stream-file-send`'s `file` is a `file-pick` handle (§11.7, *Files*), a string;
  `offset` and `length` are counts. A handle the host does not hold, a range past the file's end,
  or a stream this host did not open is a `ValueError`. It sends as credit comes, posts the
  fraction sent on the channel `room-stream-file-send.progress` in the program's scope, and
  raises when the stream ends before the range is sent.
- **Failures.** A failure is a `RuntimeError` with `code` and `reason` fields. `code` is how the
  stream ended, when it has; `unknown` for a handle the verb cannot use (one this host does not
  hold, or not in that role); `unavailable` when the document's host has joined no relay.
  `room-stream-open` raises with `refused`, `limit`, `gone` or `error` and the reason the
  receiver or the relay gave. In `init:` an open with no answer in 50 s is a `TimeoutError`. An
  argument of the wrong type is a `TypeError`.
- **The relay.** Stock `arisrv` carries streams unless it runs with `--bind-writes off` or
  `--stream-max 0`. It admits an open only when both ends are joined in its room; the relay's
  program then decides (§8.6, `server:`). It refuses an open, or ends a stream, with `limit` past
  8 streams open each way on a connection (`--stream-max`), 60 opens a minute
  (`--stream-opens-per-minute`), a 256 KiB frame (`--stream-chunk-max`), 4 MiB of credit
  outstanding on a stream (`--stream-window-max`), or 16 MiB queued for a connection
  (`--stream-queue-max`), which ends every stream of that connection. When a connection goes, it
  ends that connection's streams, `gone` to their other ends.

**Guide:** §10.9, §9.8.8; [RELAY_STREAMS.md](roadmap/RELAY_STREAMS.md).

#### Relay calls

**Registered:** `register_room_call_intrinsics` (`conference/room_calls.cpp`), from
`attach_relay`; relay hosts and conference hosts. **Lanes:** action, and `init:`, where they
block.

| Verb | Arguments | Result |
|---|---|---|
| `room-call` (async) | "fn" arg… | the relay function's value; one dict argument is keyword arguments |
| `room-call-opts` (async) | `{key timeout}` "fn" arg… | the same |
| `room-run` (async) | source arg… | the value of the program's last form; bytes are a WebAssembly module, whose `run` export runs |
| `room-run-opts` (async) | `{timeout export}` program arg… | the same |

- These raise: no relay joined is a `RuntimeError`, a refusal a `PermissionError`, no reply in
  time a `TimeoutError`, any other failure a `RuntimeError`. Bad arguments are a `TypeError`.
- Progress is written at `<scope>.calls.<fn>.progress` and `.message`.

**Guide:** §9.7.1, §9.8.1.

#### Relay links

**Registered:** `attach_relay_links` (`conference/relay_links.cpp`), from `attach_relay` and, in
arigl's conference mode, `attach_document_relay` (`src/arigl/main.cpp`); relay hosts and
conference hosts. **Lanes:** action.

A document opens links to relays while it runs, beside its `relay:` block's (§8.6). A handle names
one link: `"rl1"`, `"rl2"`, …, never reused. These verbs raise their failures.

| Verb | Arguments | Result |
|---|---|---|
| `relay-open` | url [`{call call_keys call_issuer token room name calls subscribe world}`] | the link's handle, at once; the link dials in the background |
| `relay-close` | handle | `#t` when it named a link of the calling scope not closed yet, which it closes; else `#f` |
| `relay-device-key` | url | this device's Ed25519 public key for `url`, in base64url; nothing is dialed |
| `device-sign-challenge` | url challenge | `{key signature}`, both in base64url |

- `url` is `grpc://host:port`, `grpcs://host:port` (TLS, under gRPC's default roots),
  `ws://host:port[/path]` or `wss://host[:port][/path]` (TLS, under the system's roots, §8.6
  `relay:`); in the browser build, `ws://` or `wss://`. An empty `url`, another scheme, a gRPC URL
  with a path, or a transport the build lacks (`wss://` where `relay.wss` does not hold) is a
  `ValueError`.
- The options: `call`, a call token; or `token`, a room token, with `room`, its room (`standup`);
  and `name`, the start of the participant id (`call` on a call's link, else `link`). The
  participant id is `name` with each byte that is not an ASCII letter or digit made `_`, with `n_`
  before it when it is empty or starts with a digit, then `_` and 6 random characters of
  `[0-9a-z]`.
- `relay-open` raises a `TypeError` for options that are not a dict, and a `ValueError` for `call`
  with `token`, a `call` whose payload names no call, a `room` other than its call's, a `token`
  beginning `cvc-call.`, a `room` beginning `call-` without `call`, or a token that is not one
  bearer token as sent: 1 to 4096 characters of `[A-Za-z0-9._~-]`, a call's with `cvc-call.`
  before it.
- **Where a link stands** is at `relays.<H>` in the scope of the program that opened it, written
  when it opens and each frame after as it changes:
  - `state`: `connecting`, `joined`, `ended` or `closed`;
  - `error`: `""` while the link is dialing or admitted; else why not, such as the relay's
    refusal or a lost connection;
  - `pid`, its participant id, and `room`, its room.
- A dial waits at most 10 s for the relay to admit the link.
- **A call's link** (`call`) is one connection, to the room `call-<call>`, `<call>` the token's
  `call` claim, read without checking the token. It is `joined` once the relay has written the
  member into its room. Refused or lost, it has `ended`, with the relay's reason in `error` when it
  gave one (`expired`, `full` or `refused`), and it never dials again: another needs a new token.
- **A room token's link** dials again when it is lost or a dial fails: 1 s later, then twice as
  long each time, at most 30 s.
- **A link that serves its opener** (`calls`, `subscribe`; libcvc 4.0.22). A room's link opened
  with `calls` `#t`, or with `subscribe`, serves the scope that opened it, as a mounted
  application's `relay:` block (§8.6) serves it: while it is open, that scope's `room-call`
  and `room-run` go through it, answering `unavailable` until it is joined, and the scope's
  `relay.status` is its. `subscribe` names published namespaces, a name or a list, each linked
  read-only at the same name under the scope. Each is letters, digits and `_`, not starting with
  a digit, and not `relay`, `relays`, `calls` or `conf`, or `relay-open` raises a `ValueError`;
  a `subscribe` that is not text or a list of text, or a `calls` that is not a boolean, is a
  `TypeError`. `subscribe` implies `calls`. Either one with `call`, or in a program whose scope
  is the app's root, is a `ValueError`, as is either one while another of the scope's links
  serves it. Closed, the link serves the scope no longer: its calls go through its `relay:`
  block again, or through none. The namespaces it linked stay, with what they last held.
- **A world link** (`world`; libcvc 4.0.23). A room's link opened with `world` `#t` carries the
  user who walks the document's world alone into its room, where the relay's world holds them,
  and the user leaves the document's world meanwhile. Only a host that walks such a user hands one
  over: in libcvc, `arigl` running a document (not in its conference mode) whose world has a user
  walking alone.
  - Its leaves at `relays.<H>` are the host's. arigl's are `connecting` until the relay has placed
    the user, then `joined`; `ended`, with why, when the relay does not answer within 8 s or is
    lost for more than 20 s (it is dialed again meanwhile); and `closed` once closed.
  - When the room's world comes from the same document (the same file, by its SHA-256), the
    relay starts the user where they stood, unless that document's `world:` has
    `spawns: { near: false }`; otherwise at one of the relay's spawns. While the user is in such
    a room, the document's own world is paused (its clock's `paused_key` holds 1, §9.10), and it
    is set back as it was when the user is back.
  - `relay-close`, the document loading again, or the link ending hands the user back to the
    document's world: where the relay last had them when the room runs the same document, else
    at one of the document's spawns.
  - A `world` that is neither a boolean nor nil is a `TypeError`. `world` `#t` with `call`, with
    `calls` `#t` or with `subscribe` is a `ValueError`. On a host that walks no user to hand
    over, or while another world link of the host's is open (not yet closed), it is a
    `RuntimeError`; so is the host's own refusal (arigl's: no user walks the world alone, the
    room is `local`, or the user is in a relay's room already).
  in the room and chat verbs, and in a media verb's `link` (*Media and GL streams*). Every link
  closes as the document loads again, and a mounted application's links close as it closes.
- **The room and chat verbs** (*Rooms and chat*) take a link's handle as a room: the link's room,
  with the link's participant. `room-join` takes it as `endpoint`, with `room` `""` or the link's
  room. On a call's link `room-join` writes no presence: the relay joined the member.
- **More than one relay.** Each link sends only its own participant's subtree and takes only its
  own room. Once a link is open, the `relay:` block's connection, and arigl's conference, do the
  same.
- **The device's keys.** `relay-device-key` and `device-sign-challenge` use the key this device
  derives for the exact text of `url`, the key a `relay-open` of the same text proves to the
  relay. A host with no device key (a build without OpenSSL, or no seed) raises a `RuntimeError`.
  For both, an empty `url`, or a NUL in it, is a `ValueError`.
- `device-sign-challenge` signs the bytes `txwtf-guest-v1`, a NUL, `url`, a NUL and `challenge` as
  given, with this device's key for `url`, a TX.WTF instance's base URL. `key` is the public key
  and `signature` the Ed25519 signature. An empty `challenge`, or a NUL in it, is a `ValueError`.
- **A sandboxed program.** None of these verbs is sandbox-safe (§11.1). Granted them, a sandboxed
  program never uses this device's keys: its `relay-device-key` and `device-sign-challenge` are a
  `PermissionError`. Its `relay-open` is a `PermissionError` unless its own network reaches the
  relay's origin (`https://host:port` for `grpcs://` and `wss://`, `http://host:port` for
  `grpc://` and `ws://`): the network on for it, and the origin allowed (`net.origin`, §11.9).

**What a relay requires to admit a call's link.** A relay with call rooms (`arisrv --call-keys`,
with `--call-issuer` and `--call-audience`) admits a call's link when all of these hold:

- Before anything is sent, it checks the token: its signature under one of the relay's call keys,
  `iss` the relay's `--call-issuer`, `aud` its `--call-audience`, its times (30 s of skew; at most
  300 s from `iat` to `exp`), and a `jti` the relay has not taken before. A token whose `exp` has
  passed is refused as `expired`.
- Within 10 s of opening, the device proves the key the token's `dk` names.
- The participant id is an identifier of at most 64 bytes, not beginning with `_`, and not another
  member's in that call.
- The room has fewer members present than the token's `max` and `--call-max-members` (8) allow. A
  call the relay has no room for yet needs fewer than `--call-rooms-max` (64) call rooms there.
  Either refusal is `full`.
- From a call's member the relay passes on `mic`, and `camera` only when the token's `media` is
  `video`, to the room's other members only.

**End-to-end encryption.** A call's media is end-to-end encrypted, and fails closed.

- `relay-open` with `call` needs `call_keys`, TX.WTF's call key set (a JWK Set, as text), and
  `call_issuer`, TX.WTF's base URL. Without either, or with a `call_keys` that is not a key set
  (a JSON object whose `keys` holds at most 64 keys, no `kid` twice), it is a `ValueError`.
- Once the relay admits the link, this member's own token must verify under `call_keys`, with `iss`
  `call_issuer`, and name this device's key for the relay as its `dk`. Otherwise, or in a build
  that cannot encrypt, the link sends no media and drops all it takes.
- A member is verified when its token, as the relay shows it, verifies under `call_keys` with `iss`
  `call_issuer`, the `aud` of this member's token, this call, and an `exp` at most a day past; that
  token's `dk` is the device key the relay shows for the member; and the member's hello is signed
  by that key, for that token. A member wraps its sender key only for members present and
  verified, and opens only verified members' frames.
- A frame is sent only sealed under this member's sender key: until it has one, nothing is sent. A
  frame that does not open is dropped.
- The state, under `relays.<H>`:
  - `call.e2ee`: `on` while another member present is verified, else `waiting`; `refused: <why>`
    when it could not start;
  - `call.members.<pid>`, for each other member present: `verified` (`"1"` or `"0"`); `name`,
    `sub` and `guest` from its token once verified; else `why` it is not;
  - `call.safety`: the safety code, 20 digits in 4 groups of 5, `""` until another member
    verifies. It changes only when the set of verified members' devices does, this one's
    included. `call.safety_members` is how many devices it covers;
  - `media.<pid>.e2ee.ok`, `.failed` and `.nokey`: that member's frames opened, failed, and with
    no key to open them, written each second.

**Guide:** §9.8.9, §9.8.10; [ARIADNE_CALLS.md](roadmap/ARIADNE_CALLS.md) §2 to §4.

#### Tones

**Registered:** `register_audio_tone_intrinsics` (`conference/audio_tone.cpp`), from
`register_room_intrinsics`; relay hosts and conference hosts. **Lanes:** action.

A tone plays through the application's one audio output, the one a call's voices play through. It
only plays: nothing of it is captured or sent.

| Verb | Arguments | Result |
|---|---|---|
| `audio-tone` | key [`{hz amp on_ms off_ms}`] | `{ok: true}`; `{ok: false, error}` with no audio output, or with the cap of tones playing |
| `audio-tone-stop` | key | `{ok: true}`; the tone leaves the mix at once |

- `audio-tone` starts `key`'s tone, or keeps it playing: each call feeds it to 0.12 s past now, so
  a tone runs dry soon after its calls stop. A program calls it each tick while it should sound.
- The tone repeats a cadence from its first call: `on_ms` of sound (1000; 1 to 60000), then
  `off_ms` of silence (2000; 0 to 60000). The sound is the mean of sines at `hz` (440; a number,
  or a list of 1 to 4, each 20 to 20000), times `amp` (0.15; 0 to 1), ramped in and out over
  10 ms.
- A `key` that is not a string is a `TypeError`; an empty one, or one over 64 bytes, a `ValueError`.
  Options that are not a dict, or a value of the wrong type, are a `TypeError`; a value out of
  range is a `ValueError`. Other keys are ignored.
- The tones are the application's: a `key` names one tone for every document.
- At most N tones play at once. N is the setting `ariadne.limits.audio_tones` at the application's
  root, read at each new `key`: a decimal integer from 1 to 64. Unset, or set to anything else, 0
  included, N is 4. A new `key` first drops every tone not fed for 1 s; then, with N playing, it
  gives `{ok: false, error}`. A `key` already playing is fed whatever the cap.
- The host sets it, or a document's `state:` with the key `/ariadne.limits.audio_tones` (§8.3);
  a sandboxed document seeds no key starting with `/`.
- On a host with no audio output (`audio.out`, §11.9), or whose output device does not open,
  `audio-tone` gives `{ok: false, error}`.

**Guide:** [ARIADNE_CALLS.md](roadmap/ARIADNE_CALLS.md) §5.1.

#### Speech

**Registered:** `register_speech_intrinsics` (`speech/speech_intrinsics.cpp`); `ari`, and the
hosts built on cvcGL (`arigl`, `arigl-web`, `ariglx`, pycvc_gl). **Lanes:** action, on the host
thread: a document whose programs run in a worker group does not get these forms (a call is a
`NameError`).

Speech to text and text to speech, through the providers the host has: an engine on this device,
in the browser, or on the room's server. In SP0 the only provider is a fake one for tests. A host
gets it when its environment has `CVC_SPEECH_FAKE=1`: it hears each sound in a recording as
"sound N", and speaks each piece of text as a tone, 0.06 s per character. Engines come with SP1 and
SP2. **Guide:** [ARIADNE_SPEECH.md](roadmap/ARIADNE_SPEECH.md).

| Verb | Arguments | Result |
|---|---|---|
| `speech.transcribe` | SOURCE [`{model language placement options}`] | `{text segments language duration model provider where why}` |
| `speech.say` | TEXT [`{model voice language speed placement to options}`] | `{voice pieces duration to [uri] model provider where why}` |
| `speech.text-of` | FILE [`{max_bytes}`] | `{text type name chars pages title}` |
| `speech-listen` | SOURCE TARGET [`{model language placement options}`] | the job's pid |
| `speech-stop` | TARGET | `#t` when a listener was asked to stop; `#f` when none is running |
| `speech.models` | [TASK] | a list of `{id task family provider where tier licence bytes languages voices streams installed params}` |
| `speech.voices` | MODEL | a list of `{id name language}` |
| `speech.caps` | | `{providers asr tts live output <provider>: {...}}` |
| `speech.prefs` | | `{asr_model tts_model voice language placement server_audio}` |
| `speech.prefs-set` | a dict of choices | the choices after the change |
| `speech.forget` | a clip's URI | `#t` when the clip was kept |

- `speech.transcribe`, `speech.say` and `speech.text-of` are jobs: each has the waiting form, an
  `-async` form and a `-start` form that publishes its keys at a target, as the other job verbs do
  (§ Geometry and volume jobs). `job.cancel` cancels one.
- A recording's SOURCE is `(dict "file" H)` with H a handle from `file-pick` (`"file:N"`, or its
  dict), a `file-pick` dict itself, `(dict "bytes" B "type" T "name" N)` with B bytes (an
  `http-request` body), or `(dict "uri" U)`. A `speech://` URI is a clip `speech.say` kept; an
  `http:` or `https:` URI is refused: fetch it with `http-request` and pass its body. In SP0 the
  recording must be a WAV file (8-, 16-, 24- or 32-bit PCM, or 32-bit float; its channels are
  averaged); other formats come with SP1's decoder.
- Live audio is a stream: `(dict "stream" TOKEN)`, TOKEN as `stream-open` gave it, an f32 audio
  stream such as the conference component's `mic_token`. `speech-listen` takes one of the stream's
  subscriber places, so the stream must be opened with one more `expected_subscribers` than its
  other readers; when it has none free, the call raises a `RuntimeError` that says so.
- `speech-listen` writes at TARGET the job's keys (`busy`, `status`, `progress`, `pid`, `result`)
  and `partial` (what is being said, as heard so far), `final` (every final text, one a
  line), `finals` (how many), `heard` (seconds), `segments` (data: `{start end text}`),
  and the choice's `provider`, `where`, `model` and `why`. A second `speech-listen` at the same
  TARGET replaces the first. It stops when `speech-stop` asks, when the stream closes, or when the
  job is cancelled; what it was hearing then is kept as final, and the stream's place is given back.
- `speech.say` splits TEXT (at most 4 MiB) into sentences and lines, at most 400 characters each,
  and speaks them in order. `to` is where the audio goes: `"local"` (the default) plays it through
  the application's audio output, in time, and the call returns once it has played; `"clip"` keeps
  it, and the result's `uri` (`speech://clip/N`) names it; `(dict "stream" TOKEN)` publishes it
  into an f32 audio stream, resampled to the stream's rate, in its frame size. With no audio output,
  `"local"` raises a `ValueError`. Cancelled, it goes quiet at once. `speed` is 0.25 to 4 (1).
- The application keeps at most 64 clips, 256 MiB in all; `speech.forget` lets one go. A clip
  resolves as a WAV file at its URI.
- `speech.text-of` reads a picked file, a `file-pick` dict, `(dict "file" H)` or
  `(dict "bytes" B "type" T "name" N)`, at most `max_bytes` (8 MiB; 1 to 64 MiB). In SP0 it reads
  plain text and Markdown (as text), in UTF-8 or UTF-16 with a byte-order mark; line ends become
  newlines. A file with a NUL, or not valid UTF-8, is a `ValueError`; PDF, HTML, DOCX, ODT and EPUB
  come with SP11. `pages` is 1 and `title` is nil until then.
- The model is `model`, else the user's choice (`asr_model` or `tts_model`), else the first a
  provider here has. A model no provider has is a `ValueError` that says how to install one: it is
  never swapped for another. The voice is `voice`, else the user's voice when no `model` is given,
  else the model's first; a voice the model lacks is a `ValueError`.
- Each job writes the choice at the document's root: `speech.provider`, `speech.where`,
  `speech.model` and `speech.why`. Providers on this device are tried first. A provider off the
  device is used only when `speech.room.server` is set at the document's root; it takes audio only
  when the user's `server_audio` is `allow`, and never when `speech.room.call` is set (a call
  room's audio is end-to-end encrypted). `placement` (the parameter, else the user's, else `auto`)
  is `local`, `server`, or a provider's name.
- `speech.models`, `speech.caps` and `speech.prefs` mirror what they return at the document's root
  for widgets: `speech.models.<asr|tts|all>` (data) and its `.count`; `speech.caps.*` (true and
  false as 1 and 0; `speech.caps.providers` as names joined by commas); `speech.prefs.*`.
  `speech.caps`'s `output` says whether the host has an audio device; asking does not open it.
- The user's choices are the application's, for every document, and are kept across runs in the
  host's settings store under the name `speech`. Each value is at most 256 bytes, with no control
  characters; `server_audio` is `allow`, `ask` or `deny`. A key the form does not know, or a value
  it refuses, is a `ValueError`. When the store cannot save them, they hold for this run and
  `speech.prefs.saved` says why.
- `options` are passed to the engine; a provider refuses options it does not know.

#### Geometry and volume jobs

**Registered:** `register_cvcgl_extensions` (`src/cvcGL/ariadne/extensions.cpp`); GL hosts.
**Lanes:** action, and `init:`, where the waiting form blocks.

Each job verb `op` has three forms:

- `(op input… [params])` waits for the result (async).
- `(op-async input… [params])` returns a future.
- `(op-start input… [params] target)` returns the job's pid at once. It writes the job's progress
  under `target` (`busy stoppable status progress phase stats.work_ms pid`) and, on success,
  stores the result on `target.result`'s data channel. A failure goes to `status` and the
  notification feed.

An input is a data object or a state path holding one. A path with no such data is a
`ValueError`; params with an unknown key, the wrong kind or a value out of range are a
`ValueError` listing each problem.

| Verb | Inputs | Result |
|---|---|---|
| `cocone.tight` | geometry | `{surface triangles surface_points points duplicates robust_dropped cells inside_cells warnings}` |
| `hls.surface` | geometry (its points) or molecule (its atoms) | `{volume isovalue source inputs iterations dims offset min max band time}` |
| `mol.hls` | molecule | as `hls.surface` |
| `segment.seeded` | volume, point classes | `{labels classes border class_names class_voxels automatic_seeds classified_seeds t_low_normalized t_high_normalized warnings}` |
| `segment.critical-points` | volume | a point-classes object |
| `segment.surfaces` | labels volume | `{labels surfaces voxels warnings}` |
| `volume.filter` | volume | a volume |
| `grid-contours.tile` | curves | `{surfaces warnings}` |

Plain verbs of the same families:

| Verb | Arguments | Result |
|---|---|---|
| `grid-contours.info` | curves | `{frame curves points objects}` |
| `grid-contours.stack` | curves [axis] | a contour stack; `axis` is `x`, `y` or `z` (the default) |
| `grid-contours.from-stack` | stack frame [axis] | grid contours |
| `grid-contours.add-curve` | curves-or-nil name axis index points [closed] | new grid contours |
| `job.cancel` | pid | true when the job was asked to stop; false for no such job |
| `params.defaults` | table | a dict of the table's defaults |
| `params.check` | table dict | a list of problems; `()` when there are none |

libcvc also has installers that no shipped host calls: `contours.info`; `skeleton.compute`;
`tiler.tile`; `point-classes.add`, `.remove`, `.points` and `.info`. A host MAY register them.

**Guide:** §5.4.

#### The job layer

**Registered:** `install_jobs_intrinsics` (`src/cvc/core/jobs_intrinsics.cpp`), from
`register_cvcgl_extensions` (`src/cvcGL/ariadne/extensions.cpp`); GL hosts. A document asks for the
family with `requires: jobs`. **Lanes:** action, and `init:`.

A job verb's three forms above run one computation for the document that asked: the document waits,
or watches one node. The job layer is the same computation submitted *by name*, with an id, a
record that outlives the call, and a result read back in pages. A document submits a job and
forgets about it; the CLI, a later frame, or a server lists it afterwards.

A kind is a name an app registered (`register_default_job_kinds`: every job verb above, under its
own name, with its own parameter table). `(jobs.kinds)` lists them.

| Form | Arguments | Result |
|---|---|---|
| `jobs.submit` | kind-or-dict, the kind's inputs, [params] | the job's id, at once |
| `jobs.cancel` | id | true when it was asked to stop; false for no such job, or one already ended |
| `jobs.record` | id | a dict of the record, or nil |
| `jobs.list` | [filter] | a list of records, newest first |
| `jobs.result` | id [page] | the summary, or that page (counting from 0); nil for neither |
| `jobs.kinds` | — | every registered kind's name |

- The first argument is the kind's name, or a dict of `kind`, `owner`, `room` and `key`. A `key`
  is an idempotency key: a second submit with the same one gives the first job's id and starts
  nothing. `owner` and `room` are recorded and filtered on, and the server (§J1) limits by them.
- The inputs are the kind's own, read as its verb reads them: a data object, or a state path
  holding one. A path is resolved at the submit, and the object it names is held from then on, so a
  job that waits its turn still runs on what it was given even if the node has since gone; a path
  that names no node, or a node with no data, is a `ValueError` naming it and no job is made. A
  dict among the inputs is a `TypeError`, since an input is never a dict: that is a parameter dict
  in an input's place. A submit from outside a document (`cvc::jobs(app).submit`, the CLI) has no
  program to resolve a path under, and a job whose input is a path there fails with a message
  saying to pass the object itself.
- The parameters are checked against the kind's table at the submit: an unknown key, the wrong
  kind or a value out of range is a `ValueError` listing every problem, and no job is made. A kind
  with no table takes the dict unchecked.
- A record's dict holds `id kind owner room state phase progress error summary created started
  finished pages work_ms pid`. `state` is `queued`, `running`, `done`, `cancelled` or `failed`;
  the times are milliseconds since the epoch, 0 for what has not happened. `phase` is the
  stepper's own while it runs, and the state's once it has ended.
- The filter is a dict of `kind`, `owner`, `room`, `state` and `limit`; an empty string or a
  missing key matches everything, and a `state` that is no state is a `ValueError`.
- A failing step does not raise at the caller: the record's `state` is `failed` and its `error`
  says what happened. The same holds for a kind whose make refuses the inputs.

The layer also publishes each job under a state-tree node, for a document that wants to watch one
without asking again:

```
jobs.<id>.{kind, owner, room, state, phase, progress, error, summary, pages, created, started,
           finished, stats.work_ms, pid}
jobs.<id>.pages.<n>    the nth page, on that node's data channel
```

`progress` is a whole percentage, `summary` the result's first 400 characters as text, and `pages`
how many pages the result has. The keys are there from the submit, and a watcher sees them
change as the frames run. A host MAY put the layer's root somewhere else than `jobs`
(`job_service::root`).

**Guide:** [TEXMOL-F2DOCK-ARISRV-ROADMAP.md](roadmap/TEXMOL-F2DOCK-ARISRV-ROADMAP.md) §5.

#### Molecules

**Registered:** `install_molecule_intrinsics` (`src/cvc/mol/molecule_intrinsics.cpp`), from
`register_cvcgl_extensions` (`src/cvcGL/ariadne/extensions.cpp`); GL hosts. **Lanes:** action,
and `init:`, where a job's waiting form blocks.

These verbs read molecules, the fields and surfaces made from them, and F2Dock's docking runs. A
molecule input is a data object holding a molecule, or a state path naming a node whose data
channel holds one: a `data:` entry's `data.<name>.molecule`, a `type: molecule` node's
`<node>.molecule`, or the `molecule` that `mol.apply-pose` or `mol.f2d` gives. Every result is a
new value, and no input changes. None of the verbs reads or writes a file. `mol.hls` is in
*Geometry and volume jobs*.

The job verbs have the three forms of *Geometry and volume jobs*, and its rules for inputs, params
and failures. `params.defaults` and `params.check` know each job verb's params by the verb's
name; this family binds them, and `job.cancel`, too. A flag param is a bool (`true` or `#t`,
`false` or `#f`), the int 1 or 0, or text that reads as one, in any case and with any spaces
around it trimmed: `"1"`, `"true"`, `"yes"`, `"on"` or `"#t"`; `"0"`, `"false"`, `"no"`,
`"off"` or `"#f"`. Nil, a float, any other int and any other text are a `ValueError`.
`params.defaults` gives a flag as a bool.

| Verb | Inputs | Result |
|---|---|---|
| `mol.torsions` | molecule | a list, a dict a residue in file order: `{chain seq insertion residue kind}` and its angles |
| `mol.blur` | molecule | a volume: the atoms' Gaussian density |
| `mol.colored-blur` | molecule | `{density red green blue}` |
| `mol.ses` | molecule | a volume: the solvent-excluded surface's distance field |
| `mol.surface` | volume | `{mesh triangles area volume isovalue}` |
| `mol.skin` | molecule, geometry | `{points interior skin}` |
| `mol.populate` | molecule | `{points interior skin boundary dims}` |
| `mol.view` | molecule | `{spheres sticks cartoon atoms bonds residues}` |

- `mol.torsions` has no params, and `params.*` does not know it: a params dict is a `ValueError`.
  `chain` is the chain's whole name and `insertion` the insertion code, each `""` for none;
  `residue` is the residue's name; `kind` is `amino_acid`, `nucleotide` or `other`. An amino acid
  has `phi`, `psi` and `omega`; a nucleotide `alpha`, `beta`, `gamma`, `delta`, `epsilon`,
  `zeta`, `nu` (a list of five), `chi`, `eta` and `theta`; `other` has none. An angle is in
  radians, in (-π, π], and nil where no atoms define it.
- `mol.blur`'s params: `function` (`electron_density`, the default, `atom_hydrophobicity`,
  `residue_hydrophobicity` or `charge`), `blobbiness` (-2.3442; below 0), `resolution` (1 Å
  between grid points; above 0), `dims` (three ints, each at least 2, in place of `resolution`),
  `padding` (4, in largest radii; at least 0), `cutoff` (0.001; above 0 and below 1),
  `snap_centres` (true), `box` (six numbers, min x y z then max x y z, each max above its min, in
  place of `padding`), `color_by` (`""`, or `element`, `chain`, `residue`, `b_factor` or
  `structure`). The volume holds floats, its box the grid's. It is the density alone, with
  `color_by` or without.
- `mol.colored-blur` takes `mol.blur`'s params and needs `color_by`: without it the call is a
  `ValueError`, in every form. `density` is `mol.blur`'s volume; `red`, `green` and `blue` are
  byte volumes on its grid, each point the colour of the atom whose blob gives it the most there,
  and 0 where no atom gives it more than 0.
- `mol.ses`'s params: `probe_radius` (1.4 Å; above 0), `dims` ((64 64 64); three, each at least
  2), `depth` (3; 1 to 8), `enlarged_radius` (0 Å, added to every atom's radius; at least 0),
  `box` (as `mol.blur`'s, in place of the padded bounds), `color_by` (as `mol.blur`'s; the result
  has no colours), `texmol_quirks` (false). The field is -`probe_radius` outside the
  solvent-accessible surface, 10 `probe_radius` inside an atom's own sphere, and between them the
  distance to the solvent-accessible surface, at most 10 `probe_radius`. Its isosurface at
  `probe_radius` is the solvent-excluded surface.
- `mol.surface`'s input is a volume (`mol.ses`'s, `mol.blur`'s, `mol.colored-blur`'s `density`),
  inside where it is at least `isovalue`. Params: `isovalue` (1.4; finite), `mesh` (true).
  `mesh` is a geometry, its triangles facing out, and is empty with `mesh` 0; `triangles` is its
  triangle count. `area` (Å²) and `volume` (Å³, where the field is at least `isovalue`) are the
  field's, the same with or without a mesh.
- `mol.skin`'s surface is a geometry with a normal for each vertex, or faces to make them from
  (`mol.surface`'s `mesh`). Params: `probe_radius` (1.1 Å; at least 0), `band_width` (0.6 Å; at
  least 0), `clash_distance` (1.1 Å; above 0). `points` holds the atoms' centres, then each vertex
  moved out along its normal by `probe_radius` + `band_width`, unless a point already taken lies
  within `clash_distance` of it; `interior` and `skin` count the two kinds.
- `mol.populate`'s params: `probe_radius` (1.4 Å; above 0), `dims` ((64 64 64); three, each at
  least 2), `seed` (1). On a grid of `dims` points, each cell the solvent-accessible surface
  crosses (`boundary` counts them), taken in an order `seed` fixes, gives a skin point at its
  centre unless one already taken lies within `probe_radius` of it, in whole cells on each axis.
  `points`, `interior` and `skin` are as `mol.skin`'s; `dims` is the grid's.
- `mol.view`'s params: `style` (`ball_and_stick`, the default, `spacefill`, `sticks` or
  `cartoon`), `color_by` (`element`, the default, `chain`, `residue`, `b_factor` or `structure`),
  `atoms` (`all`, the default, `polymer` or `hetero`), `hydrogens` (true), `water` (true),
  `atom_scale` (0.25; 0.01 to 2), `bond_radius` (0.15 Å; 0.01 to 2), `bond_tolerance` (0.45 Å; 0
  to 2), `helix_width` (2.4 Å; 0.1 to 10), `sheet_width` (2 Å; 0.1 to 10), `ribbon_thickness`
  (0.5 Å; 0.01 to 5), `coil_radius` (0.3 Å; 0.01 to 5), `subdivisions` (8; 1 to 32), `sides`
  (12; 4 to 64), `sphere_detail` (1; 0 to 4), `sphere_mesh` (false), `b_range` (none, or two
  numbers, the first below the second). `spheres`, `sticks` and `cartoon` are geometries;
  `spheres` is empty without `sphere_mesh`. `atoms`, `bonds` and `residues` count what is drawn.
- A job fails with a `ValueError` on a molecule with no atoms (`mol.blur`, `mol.colored-blur`,
  `mol.ses`, `mol.skin`, `mol.populate`), a grid box flat along an axis, a `mol.blur` grid of
  65536 or more points along an axis from `resolution`, a field with an axis of fewer than 2
  points (`mol.surface`), or a surface whose normals, faces or vertices `mol.skin` cannot use. It
  fails with a `RuntimeError` for `mol.surface` with `mesh` on a host built without
  isosurfacing, and for `mol.populate` when no cell of its grid crosses the solvent-accessible
  surface.

Plain verbs of the same family:

| Verb | Arguments | Result |
|---|---|---|
| `mol.info` | molecule | `{id title atoms models chains residues helices sheets turns hetero bounds}` |
| `mol.f2d` | molecule points [params] | `{f2d molecule records interior exterior skin}` |
| `mol.dock-params` | [params] | the run parameters as a dict, `complex`'s preset applied |
| `mol.dock-input` | [params [files]] | `{input text params files}` |
| `mol.dock-read-input` | text | `{input params files}` |
| `mol.dock-read` | text | `{poses count reranked statistics}` |
| `mol.dock-results` | results | `{poses count reranked statistics}` |
| `mol.dock-poses` | results [start [count]] | a list of poses, best first |
| `mol.dock-pose` | results rank | the pose whose `rank` is `rank`, or nil |
| `mol.apply-pose` | molecule pose | `{molecule atoms}` |
| `mol.pose-rmsd` | molecule molecule | a float: the root-mean-square distance between their atoms, atom by atom |

- A wrong number of arguments is a `TypeError`, and so is anything but a string for
  `mol.dock-read` and `mol.dock-read-input`. A molecule argument is as a job's input, with the
  same failures. So is a results argument: a data object holding a run's results
  (`mol.dock-read`'s `poses`, a `data:` entry's `data.<name>.poses`) or a state path naming one.
- `mol.info`: `id` and `title` are the entry's, `""` when it has none; `atoms` counts the atoms;
  `models` is how many MODEL records the file had, 0 for none; `chains` lists the chains' whole
  names in file order, `""` for atoms with none; `residues` counts runs of atoms sharing a model,
  chain, residue number and insertion code; `helices`, `sheets` and `turns` count the secondary
  structures; `hetero` counts the HETATM atoms; `bounds` is the box of the atoms' centres,
  `(xmin ymin zmin xmax ymax zmax)`, all 0 with no atoms.
- `mol.f2d` makes F2Dock's input from a molecule and its points. `points` is a data object holding
  F2D points (`mol.skin`'s or `mol.populate`'s `points`, a `data:` entry read `as: f2d_points`),
  a state path naming one, or a list of `("I" x y z)` (an interior atom's centre) and
  `("E" x y z)` (a skin point). Its params, which `params.*` does not know: `role` (`receptor`,
  the default, or `ligand`), `skin_radius` (1.1 Å; above 0). An atom is a record once for each
  `I` point within 0.001 Å of it on every axis. A receptor adds each `E` point as a skin atom of
  radius `skin_radius` and charge 0, and leaves out the atoms no `I` point marks; a ligand ignores
  the `E` points and keeps the unmarked atoms as exterior records. `f2d` holds the records with
  their kinds, `molecule` the records as a molecule; `records`, `interior`, `exterior` and `skin`
  count them. A row that is not four items, or a coordinate that is not a number, is a
  `TypeError`; a kind other than `"I"` or `"E"`, a bad param or a molecule with no atoms, a
  `ValueError`.

`mol.dock-params` and `mol.dock-input` read a run's parameters with these keys, by the rules of
a job's params; `params.*` does not know them. The last column is what each is in F2Dock's `.inp`
file.

| Key | Default | Limits | In the `.inp` |
|---|---|---|---|
| `complex` | `unknown` | `antibody`, `enzyme`, `generic` or `unknown` | `complexType`: `A`, `E`, `G` or `U` |
| `bound` | false | | a `# bound true` or `# bound false` comment |
| `rotation_separation` | 15° | 1 to 180 | `rotFile deg<NN>.mtx`, `NN` of at least two digits |
| `rotations` | 54000 | at least 1 | `numRot` |
| `grid_spacing` | 1.2 Å | above 0 | `gridSpacing` |
| `solutions` | 20000 | at least 1 | `numSolutions` |
| `peaks_per_rotation` | 1 | 1 to 10 | `peaksPerRotation` |
| `skin_skin_weight` | 0.7 | | `skinSkinWeight` |
| `core_core_weight` | 17 | | `coreCoreWeight` |
| `skin_core_weight` | -0.2 | | `skinCoreWeight` |
| `elec_weight` | 0.86 | | `elecWeight` |
| `hbond_weight` | 0 | | `hbondWeight` |
| `hydrophobicity_weight` | 8.5 | | `hydrophobicityWeight` |
| `simple_charge_weight` | 2 | | `simpleChargeWeight` |
| `clash_filter` | true | | `applyClashFilter` |
| `vdw_filter` | true | | `applyVdWFilter` |
| `pseudo_gsol_filter` | true | | `applyPseudoGsolFilter` |
| `dispersion_filter` | false | | `applyDispersionFilter` |
| `basic_rerank` | false | | `applyBasicRerank` |
| `threads` | 4 | at least 1 | `numThreads` |
| `break_down_scores` | false | | `breakDownScores` |
| `rerank` | false | | `rerank` |
| `rerank_count` | 2000 | at least 0; above 0 with `rerank` | `numRerank` |

`mol.dock-params` then sets the seven keys of `complex`'s preset, so a value given for one of them
is replaced. `mol.dock-input` sets no preset.

| `complex` | `peaks_per_rotation` | `skin_skin_weight` | `core_core_weight` | `skin_core_weight` | `elec_weight` | `hydrophobicity_weight` | `simple_charge_weight` |
|---|---|---|---|---|---|---|---|
| `antibody` | 3 | 0.73 | 31 | -0.31 | 0.72 | 8.5 | 0.1 |
| `enzyme` | 2 | 0.78 | 5 | -0.08 | 0.15 | 9 | 5.5 |
| `generic` | 5 | 0.57 | 5 | -0.23 | 0.72 | 8.5 | 2 |
| `unknown` | 1 | 0.7 | 17 | -0.2 | 0.86 | 8.5 | 2 |

- `mol.dock-input`'s `files` is a dict of paths in the run's own file system, each a string:
  `receptor_f2d` (`.inp` key `staticMolecule`), `ligand_f2d` (`movingMolecule`), `receptor_pqr`
  (`staticMoleculePQR`), `ligand_pqr` (`movingMoleculePQR`), `receptor_quad`
  (`staticMoleculeQUAD`), `ligand_quad` (`movingMoleculeQUAD`), `rmsd_atoms` (`rmsdAtoms`),
  `rotations_file` (`rotFile`, in place of `deg<NN>.mtx`), `grid_file` (`effGridFile`;
  `fftw-rank.txt` by default) and `output` (`outFile`); `extra` is a dict of any other `.inp`
  key to its value, a string or a number. Another key is a `ValueError`; `files` or `extra` not
  a dict, or a value of another kind, a `TypeError`.
- `input` is the run's input as one data object, which `data-save` writes as a `.inp`. `text` is
  that file's text: `#` comment lines, `# bound` among them, then a `key value` line for each
  non-empty path, each key of the table and each `extra` entry, `extra` last. A number is the
  shortest text that reads back as it, a flag `true` or `false`. `params` and `files` are the
  input's, every key present.
- `mol.dock-read-input` reads a `.inp`'s text, as a `data:` entry reads a `.inp` file (`as:
  dock_input`, the default for `.inp`), which puts the input at `data.<name>.input`. Each line is
  `key value`, the key in any case; a `#` line is a comment, but `# bound` sets `bound`. It sets
  the table's keys and `files`; `rotFile deg<NN>.mtx` sets `rotation_separation` and leaves
  `rotations_file` empty; any other key goes to `extra`, as text. The values are not checked
  against the limits. A key with no value, a `complexType` not starting with `A`, `E`, `G` or `U`
  in either case, or a number or flag that does not read is a `ValueError`. A flag reads `true`,
  `false`, `1`, `0`, `yes`, `no`, `on` or `off`.
- `mol.dock-read` reads F2Dock's pose table from its text, as a `data:` entry reads a `.out` file
  (`as: dock_results`, the default for `.out`; F2Dock's own `<name>_out.txt` needs the `as:`),
  which puts the results at `data.<name>.poses`. Its lines are `# OUTPUT FORMAT: <n>`, a
  `# COLNAME <name> …` line for each column in the rows' order, and the rows, separated by
  whitespace, between `# START PEAKS` and `# END PEAKS`; other `#` lines carry the statistics.
  Columns are found by name, so the 29-column table, the 32-column one and GB-Rerank's, with four
  more, all read. No `# START PEAKS` line, no `# OUTPUT FORMAT` or named column before it, no
  `rank` column, a row whose count of values is not the count of `COLNAME` lines, or a value that
  is not a number is a `ValueError`.
- `poses` is the results as one data object, the poses best first: by `new_rank` in a reranked
  table, else by `rank`. `count` is how many; `reranked` is whether the table has a `new_rank`
  column. `data-save` writes results as such a table, its rows worst first.
- `statistics` holds what the table's comment lines say, nil for a number they lack: `columns`
  (the `OUTPUT FORMAT` number), `peaks`, `rotations`, `rotation_share` (per cent),
  `grid_spacing` (Å), `score_scale`, `compute_seconds`, `total_seconds`, `rerank_seconds`,
  `centers` (a list of `(x y z)`, one a conformation), `best_rmsd`, `best_rank`, `best_score`,
  `good_peaks`, `good_rmsd_cutoff`, `highest_good_rank`, `hits_in_range` (six counts: the good
  peaks in the first 1, 10, 100, 1000, 10000 and 100000 ranks) and `parameters` (a dict of each
  `key = value` line after `INPUT PARAMETERS:` or `RERANKING PARAMETERS:`, its value as text).
- A pose is a dict of its row: `rank`, `score`, `shape`, `ssr`, `ccr`, `scr`, `ssi`, `cci`,
  `sci`, `elec`, `hbond`, `hydrophobicity`, `simple_complementarity` (the column `smplcomp`),
  `vdw`, `clashes`, `pgsol`, `pgsolh`, `del_disp_e` (`deldispe`), `conformation` (`conf`),
  `rmsd` and `transform` (`mat1` to `mat12`: twelve numbers, row by row, each row three of a
  rotation M and one of a translation t). A pose with a `new_rank` adds `new_rank`, `new_score`,
  `del_gpol` (`delgpol`) and `area_proportion` (`areaprop`). A column the table lacks is nil,
  but then `conformation` is 0 and `transform` keeps the identity's entries.
- `mol.dock-poses`' `start` counts from 0 (0 by default; below 0 is 0), and `count` is how many
  (all by default; below 0, or past the end, the rest). A `start` past the end gives `()`.
  `mol.dock-pose` finds the pose by its `rank`, not its `new_rank`. A `start`, `count` or `rank`
  that is not a number is a `TypeError`; a float is truncated.
- `mol.apply-pose`'s pose is `mol.dock-pose`'s dict, whose `transform` it takes, or a list of
  twelve numbers. `molecule` is the molecule with each atom's position x moved to M x + t, all
  else as it was; `atoms` is its atom count. A dict with no list `transform`, or a list that is
  not twelve items, is a `ValueError`; another value, or an item that is not a number, a
  `TypeError`.
- `mol.pose-rmsd` of two molecules with different atom counts is a `ValueError`; of two with no
  atoms, 0.
- The volumes and meshes these verbs make print (§11.1) as `#<volume ...>` and `#<mesh ...>`,
  and their other data objects as `<data_object:TYPE>`: `cvc::mol::f2d_points`,
  `cvc::mol::f2d_molecule` (`mol.f2d`'s `f2d`), `cvc::mol::molecule`, `cvc::mol::dock_input` and
  `cvc::mol::dock_results`.

**Guide:** §5.4, §5.17.

### 11.8 What a host may add

A host MAY add verbs to its documents' programs. A verb a host adds is used as a built-in is, and a
document declares that it needs one with `requires:` (§11.9).

| API | What it adds |
|---|---|
| `register_action_intrinsics(app, [key,] provider[, affinity])` | a provider that binds functions into every program of every document on the application, after the state verbs; a provider under the same `key` replaces it |
| `Runtime::add_program_intrinsics(provider[, affinity])` | a provider for one document's programs, after the application's |
| `AppRuntime::register_function(name, fn)` | a function of arguments, run in the program's step |
| `AppRuntime::register_async_function`, `register_async_work_function` | an async verb (§11.1), with its `-async` form |
| `AppRuntime::register_verb(name, fn)` | a function of no arguments that gives nil |
| `AppRuntime::register_async_verb(name, fn)` | an async function of no arguments that gives a string |
| `cvc::state_exec::register_async_fn(env, host, name, …)` | inside a provider: an async verb and its `-async` form |
| `Runtime::register_read_function` | a function on the read lane only |
| `Runtime::on(name, fn)`, `AppRuntime::on` | a bare-name action (§7.5) |

- A provider runs each time a program's environment is built, so a verb registered later is
  there in the next program.
- A provider's affinity says where its functions may run when a document runs in a scheduler
  group of its own (§7.4): `any` anywhere; `host_proxied` on the host's thread, through a proxy;
  `host_only` only in the host's group. A document that would call a `host_only` verb runs in
  the host's group.
- A Python host adds functions with pycvc: `pycvc.host_function(name, fn, is_async, with_call,
  done_channel)` registered on an `AriApp` or `AriRuntime`; `AriRuntime.register_verb` and
  `register_async_verb`. A scripting host (`arix`, `ariglx`) adds each function a document's
  `python:` block exports (`@export`, or `export:`), before `requires:` is checked. A Python
  exception is a `PythonError` in the program.
- A scripting host's pure exports are read functions, on the read lane, under the names the
  document gives them.
- libcvc registers these bare names: `quit`, with `register_quit` (§11.7); `sim.step`,
  `sim.restart` and `http_cache.clear`, on every AppRuntime.

**`cvc exec`** ([CLI_GUIDE.md](CLI_GUIDE.md), "Script Arguments") is a host of a script with no
document. Every word after `-f FILE` or `-e EXPR` is the script's: it publishes them, read-only,
as `args:` publishes a document's (§8.1), the list at `argv` (`@argv` gives them joined by
spaces, `(state-data-get "argv")` the list), and binds one verb (`script_args.h`):

| Call | Result |
|---|---|
| `(parse-args [description] entry…)` | the script's typed arguments, a dict of name to value; each also published at `args.<name>` |

- An entry is a list `(name [type] key value …)`: the name and the keys of an `args:` entry
  (§8.1), a symbol or a string each. `type` is `string` (the default), `bool`, `int` or `float`;
  the keys are `default`, `help`, `required` and `positional`, `default` a string, a bool or a
  number. An entry a malformed `args:` block would refuse is a `ValueError` with the loader's
  reason (`parse-args: args.n: default 's' is not an int`), a value of the wrong type a
  `TypeError`, and nothing is parsed.
- The words are parsed as a document's `argv` is: `--name value`, `--name=value`, a bare `--name`
  (or `--no-name`) for a bool, the positionals in order, and `--` before words that start with
  `-`. With `--help` or `-h`, the script's run ends there, and `cvc exec` prints the usage (the
  description, then each argument's line) on stdout and exits 0. With words the entries do not
  accept, the run ends there, and `cvc exec` says what is wrong and prints the usage on stderr and
  exits 2. Ending the run kills every process it started.

`script-step`, `script-reply`, `script-callee`, `script-arguments`, `script-awaited`,
`script-finish` and `script-lock` (`script_engine.cpp`) drive a scripting host's engine, and
`job-step` and `job-finish` (`sliced_task.cpp`) a sliced job. They are bound only in those
internal programs; a document cannot call them.

**Guide:** §9.1, §9.3, §9.6, §10.1;
[STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md) §6, "Async Functions".

### 11.9 Declaring what a document needs

A document lists what it cannot run without in `requires:` (§8.1), and asks at run time with
`(has? name)`. Both answer the same question for one name, which is one of:

- **A grant token**, what a mounted document asks of the document that loads it: `delegate.keys`,
  `delegate.pointer`, `delegate.signals`, `extend.menubar`, `extend.context_menu`,
  `extend.settings`, `extend.tray`, `access.settings`, `access.settings.read`,
  `request.main_view`, `request.main_window`, `request.open`, `net.origin`, `proc.run`. A mount
  holds a token when it
  asked for it and its slot granted it (§4.4, *Grants*); `request.open` holds only while a document around the
  mount has a `mounts:` slot to open a document in. The outermost document holds every
  `delegate.*` and `extend.*` token, `net.origin` and `proc.run`, and no `access.*` or
  `request.*` token.
- **A capability token**, a fact about the host: `gl.scene`, `gl.scene.shaders`, `scene.physics`,
  `gl.ui.shaders`, `gl.shaders`, `gl.view`, `ui.windows`, `ui.menubar`, `ui.color`,
  `ui.group_click`, `ui.fullscreen`, `ui.maximize`, `ui.context_menu`, `input.mouse`,
  `input.keyboard`, `input.on_change`, `raster.bitmap`, `term`, `term.kitty`, `term.sixel`,
  `net`, `net.auth`, `net.auth.persist`, `image.url`, `image.background`, `image.animated`,
  `image.fill`, `image.fullscreen`, `image.badge`, `button.icon`, `button.selected`,
  `button.default`, `menu.icon`, `text.emoji`, `text.runs`, `video.decorative`, `media`,
  `media.player`, `audio.out`, `oidc`, `oidc.loopback`, `oidc.device`, `oidc.redirect`,
  `browser`, `relay`, `relay.wss`, `saved.mounted`, `python`, `python.<module>`, `wasm`,
  `wasm.<module>`. The guide's §5.7 says when each holds.
- **A function**: a special form, or a name the program's environment binds (§11.2 to §11.8).
  Names a document defines itself (its `functions:`, a `defun`) do not count.
- **A widget type**, built in or registered.

A name is tried as a grant token, then as a capability token, then as a function, then as a
widget type.

At load (§5.1), a required entry the host lacks refuses, and an optional one warns; a test run
reports that warning as a note and does not fail on it (§8.3). The reader also scans the document's
programs for the functions they call (its `tests:` only in a test run, §8.3), and warns once for
each name the host lacks that `requires:` does not list. The scan skips special forms, quoted data,
names the program binds itself and the scope's `functions:`. It cannot see a name built at run time
or passed to `apply`, so it only warns; `requires:` is the authoritative list. A call behind a
`(has? …)` guard is still scanned, so a document lists that name as `optional: true`.

**Guide:** §5.7.

## 12. Where libcvc 4.0.24 differs

None known: libcvc keeps every rule above. A difference found later is listed here, as a defect in
libcvc to be fixed in the code, until it is fixed.

## 13. Not yet specified

None. A part of a document found unspecified later is listed here until it is specified.

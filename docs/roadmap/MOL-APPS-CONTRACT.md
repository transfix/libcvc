# arimol, aridock and FoldHub: the state contract

This is how arimol (TexMol on Ariadne) and aridock (F2Dock on Ariadne) stay separate apps that can
still be combined into one coherent app. FoldHub, Anchor Discovery's app, is that combination.

Joe decided this on 2026-12-20: cyconv's D15–D18, and
[VOLROVER-TEXMOL-APPS-ROADMAP.md](VOLROVER-TEXMOL-APPS-ROADMAP.md) §9 item 10. Docking itself is
[TEXMOL-F2DOCK-ARISRV-ROADMAP.md](TEXMOL-F2DOCK-ARISRV-ROADMAP.md).

**Where it stands (2026-12-21):**

| Piece | Status |
|---|---|
| arimol's library (`share/arimol/arimol.ari`) | Merged: transfix/TexMol#13 |
| The kinds and results tables (§2) | In review: transfix/TexMol#14 |
| aridock | Not started (transfix/F2Dock) |
| The dataset model as a libcvc component | Not started |
| FoldHub on the two libraries | Not started. FoldHub is a copy of arimol with the Docking poses window |

## 1. How the apps combine

**One scope.** A combined app `import:`s each app's library, and lays out one app: one dataset list,
one scene and one menu bar. It does not `load:` them as modules. A loaded module has a state prefix
and a scene of its own (ARIADNE.md §6.3). The receptor and the ligand, which both apps show, would
then cross between them only through `link:` holes, and each app would draw its own scene.

**Each app is two documents:**
- **its library,** `share/<app>/<app>.ari`, with functions (named `<app>-...`) and units (named
  `<app>_...`): its own windows, and its menus, each with a slot named `more` for an includer's
  items;
- **its `main.ari`,** the standalone app, which imports the library and lays it out.

**An import brings units and functions only** (ARIADNE.md §6.2). So the document that combines the
apps writes the rest itself:
- `state:` seeds for each library's keys (§2–§4);
- `init:`, calling each library's init function;
- `on_tick:`, calling each library's tick function after the components' steps;
- the menu bar, from the libraries' menu units;
- the libcvc components the menus open, with the ids the menus bind;
- the scene nodes the libraries' functions drive (§4).

**What any molecular app can use goes to libcvc** (D17): molecular windows to the `mol/`
collection, and the dataset model (§2) to a component of its own, which arirov uses too. Until a
libcvc release carries a piece, the app that needs it first keeps it in its library.

## 2. The dataset model

An app's datasets are slots on the state tree. Today arimol's library (`arimol-*`) and arirov's
`main.ari` (`arirov-*`) each hold a copy of the same model. It moves into a libcvc component (step
4), and aridock uses that.

| Key | What it holds | Written by |
|---|---|---|
| `data.d<k>` | a dataset, a slot each, never reused | the model: `data-open`, `data-load`; `data-new` for a result |
| `app.next` | the next slot's number | the model |
| `app.sets.count`, `app.sets.<i>.{slot, k, name, kind, shown}` | the data browser's rows | the model |
| `app.selected` | the selected row's slot | the data browser |
| `app.slot.<k>.shown` | whether slot k's scene node draws | the model's tick |
| `app.current.<kind>` | the current dataset of each kind, by slot | the model |
| `data.<kind>` | the current dataset's data: `data-put` of that very object, not a copy | the model |
| `app.pick.<kind>`, `app.names.<kind>` | each combo's choice, and its options a line each | the model |
| `app.status`, `app.ui.*` | the status line, and the dataset dialogs' keys | the model |
| `app.outputs`, `app.outputs_of` | the Outputs tree of the selected dataset | the model |
| `app.jobs.count`, `app.jobs.<i>.{name, keys, request}` | the Jobs window's rows, one per tool | each app's `state:` seeds |
| `app.kinds.count`, `app.kinds.<i>.{kind, label, ext}` | the kinds a dataset can be current of | each library's init |
| `app.results.count`, `app.results.<n>.{out, item, kind, label, from, shown, current, also}` | the tools' results | each library's init |

**Rules:**
- Only the model writes `app.sets`, `app.current.*` and `data.<kind>`. Tools read `data.<kind>`.
- A tool writes its results into an output dataset of its own (`data.<tool>_out`). The model takes
  each new result into a new slot.
- **Kinds** are `molecule`, `volume` and `geometry` (arimol, arirov) and `poses` (aridock). A kind
  is also the item its data is under: `data.<slot>.<kind>`.
- **Kinds and results are tables** each app adds rows to in its init, after the libraries' inits
  (step 2, transfix/TexMol#14):
  - `app.kinds.<i>`: `kind`; `label`, what the status line calls it (`poses`: "docking run");
    `ext`, the extension Save starts from. A dataset's kind is the first kind in the table whose
    item it has. `(arimol-def-kind KIND LABEL EXT)` adds a row, or changes KIND's.
  - `app.results.<n>`: `out`, the output dataset `data.<out>` a tool puts results in; `item`, the
    output there; `kind`, the new dataset's; `label`, its name before the input's (the current
    dataset of kind `from`); `shown` (`1` drawn, `0` not); `current` (`yes`, `first` when none of
    its kind is current, `no`); `also`, a dataset the result is put in as well, its slot at
    `app.<also>.slot` (`hls`), or "". `(arimol-def-result OUT ITEM KIND LABEL FROM SHOWN CURRENT
    ALSO)` adds a row, or changes OUT and ITEM's, and makes `data.<out>` the first time OUT is named.
  - They are indexed rows, as `app.sets` and `app.jobs` are, rather than keyed by kind: the order
    decides a dataset's kind, and the state tree gives a node's children in name order
    (`state-child-names`; `state-children` gives every descendant), not the order they were added.
  - The Data window's combos are a unit, `arimol_current_combo` (args `kind`, `label`, `tooltip`),
    and the window has a slot, `more`, for an includer's combos for its kinds.

## 3. Roles: receptor, ligand, docking run, pose

| Role | Key | Data | Owner |
|---|---|---|---|
| receptor | `app.current.molecule` | `data.molecule` | the model: it is the current molecule |
| ligand | `app.current.ligand` | `data.ligand`, a `data-put` of that molecule | aridock |
| docking run | `app.current.poses` | `data.poses`, a `dock_results` table | the model (kind `poses`) |
| pose | `app.view.pose` (shown or not) | `data.pose`: the ligand under the pose (`mol.apply-pose`) | aridock, through `cvc://components/mol/dock_results.ari` |

- The receptor is the current molecule. arimol's tools (its surfaces, pockets) and aridock's
  windows see the same molecule.
- At first the ligand is the first molecule that is not the receptor. The Docked ligand combo
  changes it.
- Today the ligand and the pose are arimol's, from transfix/TexMol#10 (`arimol-set-ligand`,
  `arimol-dock-tick`). They move to aridock's library when aridock starts (step 3).

## 4. Each app's part

### arimol

- **Units:**
  - `arimol_data_browser` (args `id`, `title`; slot `more`);
  - `arimol_current_combo` (args `kind`, `label`, `tooltip`);
  - the dataset dialogs: `arimol_open_dialog`, `arimol_alert`, `arimol_rename_dialog`,
    `arimol_save_dialog`;
  - `arimol_jobs` (args `id`, `title`);
  - its menus: `arimol_file_menu`, `arimol_view_menu`, `arimol_surfaces_menu`,
    `arimol_tools_menu`, `arimol_docking_menu`.
- **Functions an includer calls:** `arimol-init` once, then `arimol-def-kind` and
  `arimol-def-result` for its own rows (§2); `arimol-tick` and `arimol-take-pdb` each frame. The
  library's header lists the rest.
- **Keys of its own:**
  - `app.view.{molecule, render, hls}`;
  - `app.hls.slot`, `app.reframe`, `app.framed`;
  - `app.pdb.*`, the RCSB window's;
  - `app.seen.<out>`, `app.taken.<out>`.
- **Its tools:**
  - output datasets `su_out`, `hl_out`, `pt_out` and `ss_out`, rows of `app.results`;
  - their components' `job` args: `mol_surface`, `hls_surface`, `pocket_tunnel` and
    `secondary_structures`.
- **Scene nodes its functions drive:**
  - `molecule`, the current molecule (`arimol-reframe` reads its bounds);
  - `mol_{i}` and `set_{i}`, a node per slot (`repeat: app.next`);
  - `render`, the current volume;
  - `hls`, the last HLS surface;
  - `pose`.

### aridock (to be written, in transfix/F2Dock)

- **Its library:** `share/aridock/aridock.ari`, with functions `aridock-*` and units `aridock_*`.
- **Its windows:**
  - libcvc's `mol/dock_results.ari` (T4, built);
  - its own panels, from cyconv §9.2's list: the job table, Dock, Rerank, f2dGen and quadGen.
- **Its keys:** the roles in §3, and the poses window's `dock_results.*` (under the component's
  `job` arg).
- **Docking jobs** are `cvc::jobs` records (TEXMOL-F2DOCK-ARISRV-ROADMAP.md §5):
  - `jobs.<id>.{kind, owner, room, state, phase, progress, created, started, finished, error}`,
    with kind `dock` or `dock.rerank`, a `summary`, and result pages `pages.<n>`;
  - cyconv §9.3 calls them `dock.jobs.<id>.*`; they are the same records;
  - a local run (F4's `cvc::dock` in-process) publishes the same keys as a server run, so the job
    table reads one layout.
- **The Jobs window and docking jobs:** today a Jobs row reads `<keys>.{progress, phase, status,
  stoppable, pid}`. A `cvc::jobs` record has `state` in place of `status`, and stops through
  `jobs.cancel(id)`. The Jobs window moves to libcvc's planned `cvc://components/jobs.ari`
  (TEXMOL-F2DOCK-ARISRV-ROADMAP.md §6 item 10), which reads both.
- **Its scene node:** `pose`. The receptor is the `molecule` node.

### FoldHub (Anchor-Discovery/foldhub, private)

- It imports both libraries and lays out one menu bar: File, View, Surfaces and Tools from arimol,
  and Docking from aridock. arimol's Docking menu leaves arimol when aridock's arrives.
- Its own windows and workflow are its own, in its repository.

## 5. Names

- **Prefixes:** each library's functions and units carry its prefix (`arimol-`, `aridock-`;
  `arimol_`, `aridock_`).
  - When two imports define one name, the later one stands, with a warning (ARIADNE.md §6.6).
  - So a combined document that loads with no warning has no clash.
- **Keys:**
  - keys under `app.` are the model's or a role's (§2, §3);
  - an app's new keys of its own go under `app.<app>.`;
  - arimol's existing keys stay where they are until the model moves.
- **Window ids:**
  - an includer can give a window its own id (`args: { id: ... }`);
  - the menus bind the ids the standalone app uses.

## 6. Tests that hold it

- **Each app:**
  - `check` loads its `main.ari` with no warning;
  - a test document that imports the library alone (arimol's `tests/arimol/compose.ari`) loads
    with no warning, and its tests run.
- **FoldHub:**
  - its `main.ari`, which imports both libraries, loads with no warning, so no names clash;
  - its tests follow the roles (§3) across the two: a molecule made current in arimol's data
    browser is the receptor the docking windows use.
- **The model:** its tests (arimol's `datasets_test.ari`) move to libcvc with it.

## 7. Steps

1. **arimol's library:** transfix/TexMol#13, merged 2026-12-21.
2. **The tables:** §2's tables in arimol's library, in place of its lists: transfix/TexMol#14.
3. **aridock,** in transfix/F2Dock:
   - its library and `main.ari`;
   - the docking part of arimol's library (the ligand, the pose and the Docking menu) moves there.
4. **The dataset model and the Jobs window into libcvc,** from arimol's and arirov's copies. Both
   apps and aridock use them after a release.
5. **FoldHub on the two libraries:** it imports them from the `arimol` and `aridock` cvcpkg
   packages installed beside it, and drops its copy.
6. **Docking in the app:** this follows TEXMOL-F2DOCK-ARISRV-ROADMAP.md, F1 → F2 → F4, then F3.

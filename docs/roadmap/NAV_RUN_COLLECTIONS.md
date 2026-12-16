# Run collections: many training and evaluation runs, read by world (RC1–RC5), and shared world families (WF1–WF3)

Status: design, revision 1 (2026-12-11). RC1 is built (transfix/libcvc#1829, merged 2026-12-11). Q7 is answered
(2026-12-12: `table:` columns from state); the other questions are open. It builds on
[`WORLD_IDENTITY.md`](WORLD_IDENTITY.md) (WI1–WI5, built: a world's spec, id and digest; families, splits and sealed
sets; `coef_trainer` on a world list) and on the nav lab ([`../NAV_LAB.md`](../NAV_LAB.md),
[`../NAV_SCRUB.md`](../NAV_SCRUB.md): arms, the run log, replay, the scrubber).

## 0. What is asked

The owner, 2026-12-11: expand the worlds trained on, now that every generated world has a stable hash, and "add an
ariadne component for cvc::nav that acts as a reader for a collection of training runs, including playback/scrub if
available". A downstream application then extends the component with its own data on top. "The goal is to really
drill down into the terrain scenarios that make the overall performance better."

So, in libcvc, public, naming no application:

1. **A run collection:** many training runs and many scored episodes, each keyed by the world it ran on (id, family,
   member, split, role), read as one thing.
2. **A reader** in the library: list, filter and group the runs by their worlds' parameters; aggregate a metric
   against a parameter with honest intervals; contrast two policies on the same worlds.
3. **An Ariadne component** that shows all of that, and opens any run in replay or the scrubber on the common world,
   rebuilt from the run's world id.
4. **Extension points**, so an application adds its own columns, windows and overlays without touching the base
   component.
5. **Shared, wider world families**, in libcvc, so every trainer and harness draws from one set instead of forking
   its own (WF1–WF3).

## 1. What exists, and what it lacks for this

| Piece | Where | What it gives | What it lacks here |
|---|---|---|---|
| World identity | `cvc/world/world_spec.h` | `world_spec`, `world_id`, `world_short_id`, `world_registry` (`find` by id or prefix, `load_jsonl`), `world_digest`, `generate_world(app, spec)` | nothing |
| Families and splits | `cvc/world/world_family.h` | `world_family::member(i)` → spec, `member_id(i)`; `world_split_members(split, role, &family)`; `sealed_store` | **no lookup by name, and libcvc ships no family**; a member's parameters as a flat map are file-local (`canonical_params`, `world_family.cpp`) |
| The run log | `cvc/nav/run_log.h`, `cvc.nav.run_log/v1` | every tick's poses, drive telemetry, books, plant ledger and Stats row, per arm; legs; columns found by name | **no world id, spec or digest in the header** (`world` is a free host object; the scrubber's `world_id` is a label like `nav-lab:<label>`); the seed is written as a double; no per-pair columns; no intervals or events |
| Arms | `cvc/nav/nav_arms.h` | arms run side by side on the same world, start and seed | **no file of per-episode outcomes**: an arm's result lives only in its run log's end record |
| Scorecards | `nav_scorecard`, `aggregate_nav` (`cvc/nav/nav_stats.h`) | the scorecard and its aggregate | `to_json` only, no reader |
| Training histories | `cvc.nav.coef_train_history/v1` (WI5), `read_training_history` (`cvc/nav/nav_scrub.h`) | the header names the family, split, role and worlds; each step its world; checkpoints | `read_training_history` drops the header's world fields |
| Replay | `replay_view`, `play_head` (`play.pos`, `play.t`, `sim.paused`, `sim.speed`) | plays a run log, the Stats and Ledger at the play head | finds its world from host keys, not an id |
| The scrubber | `scrub`, `scrub_view`, `grid_scenario` | every checkpoint of a history on one scenario, cached as run logs | one history at a time |
| The common world | `SceneWorld` (`cvc/ariadne/scene_world.h`): `grid(id, cell)`, `world_geometry(id)`, `follow_generated(node, spec)`, `scene.world.id`/`digest` | one world per document, rebuilt from a spec | nothing |
| Widgets | `table:` (real columns, `sort`, `select`, `on_select`), `chart:` (line series, `points` style, bands `lo`/`hi`, markers, `cursor`, `pick`), `heatmap:` (`rows`, `cols`, `cells.r.c.v`, `pick`), `settings:` | everything the windows need | `table:` has no filter (the document filters); `chart:` has no bars |
| Data | `data:` block, `register_data_decoder` (ARIADNE_DATA_ROADMAP D1) | a document names data by URI (file, directory, https, cvcpkg) | no JSON-lines decoder; no directory listing beyond the `files` decoder; `file_dialog:` picks files, not folders |

Nothing in `docs/roadmap/` plans a run browser or collection reader.

## 2. A run, an episode and a collection

- **An episode** is one policy driving one world, from given starts to given goals, with a seed, for some ticks. It
  has an outcome (its metrics) and may have a run log. It is the row everything aggregates.
- **A training** is one trainer's run: a history, its checkpoints, and the worlds it drew.
- **A collection** is a directory (or an archive, or a URL) with an index of episodes and trainings, the files they
  name, and the world specs or families that resolve their world ids.

### 2.1 The index: `cvc.nav.runs/1`

JSON lines. The first line is the header; each other line is one episode or one training. Paths are relative to the
index.

```
{"schema":"cvc.nav.runs/1","name":"heldout-sweep","producer":{"tool":"...","version":"...","commit":"..."},
 "created":"2026-12-11T06:00:00Z",
 "metrics":{"reach":{"better":"higher"},"time_s":{"unit":"s","better":"lower"},"progress":{"better":"higher"}},
 "keys":["world","seed","pair"],
 "worlds":{"families":["town.family.json","cvc:open"],"specs":"worlds.jsonl"}}
{"training":{"id":"t3","history":"runs/state/seed3.history.jsonl.gz","policy":"state","seed":3,
             "split":"<split id>","role":"train"}}
{"episode":{"world":"<world id>","family":"<family id>","member":10017,"split":"<split id>","role":"validation",
            "policy":"state","training":"t3","checkpoint":400,"seed":0,"pair":12,
            "metrics":{"reach":1,"time_s":41.25,"progress":1},
            "log":"logs/ep-000123.cvcrun","trace":null}}
```

- **`keys`** names what pairs two policies' episodes: the same world, seed and pair. A contrast (§3.3) matches on them.
- **`metrics`** declares each metric's direction and unit. An episode's `metrics` may hold more than the header
  declares; an application writes its own under a prefix of its choosing (`<prefix>.<name>`), and the reader shows
  them as columns like any other.
- **`policy`** names what drove: an arm's name, a checkpoint, a constant. With `training` and `checkpoint` it points
  into a history.
- **`log`** (optional) is a `cvc.nav.run_log/v1` file, for replay. **`trace`** (optional) is an input trace, for a
  re-run.
- **`worlds`** says how the reader turns a world id into a spec: family files beside the index or shared families by
  name (`cvc:<name>`, §6), and a `world_registry` JSON-lines file (`cvc terrain family --specs` writes one) for worlds
  outside any family.

**A collection needs no index.** `cvc nav runs index DIR` (§3.4) writes one from what is already there: run logs
(each arm's end record is an episode), `cvc.nav.coef_train_history/v1` files (trainings), and the scrubber's cached
run logs (one episode per checkpoint). So libcvc's own outputs read as a collection with no producer change.

### 2.2 The world's parameters

Every episode's world becomes columns: `world.half_m`, `world.amp_m`, `world.buildings`, `world.water_level_m`,
`world.preset`, `world.ontology`, `world.city`, `world.edge`, ... (the spec's effective params, enums by name), plus
`world.family` (its name when it has one), `world.member` and `world.role`.

- They come from the spec: family + member → `world_family::member(i)` → the params. **No world is generated to list
  or aggregate.** RC1 reads them from the spec's JSON (`world_spec_json`'s `params` object); WF1 adds a public
  `world_spec_params(spec) → map<name, value>` in place of `world_family.cpp`'s file-local `canonical_params`, and
  RC1 moves to it once both are in.
- **What a policy meets is not always what the params ask for.** A districts city in a 600 m world keeps one core
  whatever `buildings` says when the relief holds water (GRL-SNAM's `docs/learning-validation.md` §12.2). So a
  collection may also carry **measured world columns**, computed once per world id from the generated world and kept
  in a `world_measures.jsonl` beside the index: blocked share of the nav grid, water share, buildings built, road
  length, relief range, clear distance from start to goal. A producer that generated the world writes them at no
  extra cost; `cvc nav runs measure` fills in the rest (about 1.5 s a world).

## 3. The reader, in the library

`cvc/nav/run_collection.h`. The logic is the library's; the CLI, pycvc and the component call it.

### 3.1 Open, list, filter, group

```
run_collection c = run_collection::open(app, {"runs/b2/index.jsonl", "runs/b3/"});
c.episodes();                     // rows: the episode's fields, metrics.*, world.*, measured.*
c.where("world.family == 'town' && world.role == 'test' && world.amp_m >= 25");
c.group_by({"policy", "world.family"});
```

- Opening several indexes (or directories) reads them as one collection, so two campaigns compare without copying.
- A row's world id that no family or registry resolves is kept and listed as unresolved, never dropped.
- `where` takes the small expression language the component's filter controls write (comparisons, `&&`, `||`,
  `in [...]`); columns by name.

### 3.2 Aggregate a metric against a parameter

`aggregate(metric, {group_by, bin: {column, edges | "family-steps" | quantiles}, ci})`:
- **Bins** over a numeric world column: given edges, the family's own step grid (each `step` value its own bin), or
  quantiles.
- **The interval** is a cluster bootstrap: resample worlds, then episodes within each world (and an outer level, such
  as training seeds, when the rows carry one), percentile, 2,000 resamples by default, seeded so the numbers are the
  same on every platform. Episodes on one world are not independent; resampling them as if they were is how
  intervals come out too narrow.
- Each cell reports n worlds, n episodes, the mean and its interval.

### 3.3 Contrast two policies on the same worlds

`contrast(metric, a, b, {bin, ci})`: B − A paired on `keys` (world, seed, pair), the same bins and bootstrap. This is
the question "in which terrain does B help, and in which does it hurt".

- **A trend over one parameter:** the slope of the paired difference against a numeric world column, with the
  same bootstrap's interval. It answers "does this parameter change the gain" in one number, instead of one interval
  per bin.
- **Multiplicity is shown, not hidden.** A table of per-bin intervals is many tests. The reader labels per-bin
  intervals unadjusted and gives beside them each bin's bootstrap p-value Holm-adjusted across the bins, and a
  Bonferroni-wide interval that holds for all the bins together; the trend is the one pre-registrable number per
  parameter.
- Episodes with no partner (a key that only one policy ran) are counted and listed, not silently dropped.

### 3.4 The CLI and pycvc

`cvc-cli` subcommands, logic in the library:

```bash
cvc nav runs index DIR                     # write DIR/index.jsonl from the run logs and histories under DIR
cvc nav runs ls RUNS... --where "..." --group policy,world.family
cvc nav runs agg RUNS... --metric reach --bin world.amp_m --group policy
cvc nav runs contrast RUNS... --metric reach --a const --b state --bin world.buildings --trend
cvc nav runs measure RUNS...               # fill world_measures.jsonl
```

pycvc: `nav_runs_open(paths)` → an object with `episodes()` (a list of dicts), `aggregate(...)`, `contrast(...)`.

## 4. The component: `nav_lab_runs.ari`

In `src/cvc/ariadne/components/`, beside `nav_lab_stats.ari`, `nav_lab_ledger.ari` and `nav_lab_scrub.ari`. A view
class in the library (`cvc::nav::runs_view`, as `replay_view` and `scrub_view` are) reads the document's choices from
state and writes the windows' cells; the `.ari` draws them.

| Window | What it shows | State it reads / writes |
|---|---|---|
| **Runs** | the filter controls (family, split, role, policy; a range per numeric world column present), and a `table:` with real columns: short world id, family, member, role, policy, checkpoint, each metric; sortable; one row per episode or per group | `runs.filter.*`, `runs.group` → `runs.table.*`; selection → `runs.sel` |
| **By terrain** | `chart:` of a metric's mean against a chosen world column, one series per policy, the interval as its band; or the contrast B − A with its band and a zero line; the trend's slope and interval in the heading. A `pick:` on a bin filters Runs to it | `runs.x`, `runs.metric`, `runs.a`, `runs.b` → `runs.chart.*`, `runs.trend.*` |
| **Map** | `heatmap:` of the metric (or the contrast) over two world columns, cells with too few worlds greyed | `runs.x`, `runs.y` → `runs.map.*` |
| **Training** | for the selected training, its history's series (`chart:`), and the held-out metric of its checkpoints from the collection's episodes | `runs.sel` → `runs.train.*` |
| **World** | the selected world: short id, family, member, role, every param, measured columns, and its digest once built | `runs.sel` → `runs.world.*` |

**Columns that follow the collection.** `table:` takes its columns from the document (`columns:` and one `cells:`
template a column), but the Runs table's columns are the collection's: its world parameters and metrics, which differ
from one collection to the next. RC2 adds, generically, **columns from state**: `columns: {bind: <key>}` reads
`<key>.<j>.{label, width, sort}` and `cells: {bind: <key>}` draws row `i`, column `j` as the text at
`<key>.<i>.<j>`, so any document can show a table whose columns it learns at run time. The fallback, if that is not
wanted, is fixed slots (world, family, member, role, policy and six chosen columns whose names show above the table),
which loses real column headers (Q7). *Built (RC2a, Q7 decided 2026-12-12):* as written, plus a column with no
`label` child takes its own value as its label; another set of columns is drawn as a new grid, and the persisted
widths are kept with the labels they were drawn for (`tree.<id>.column_labels`), so a collection never gets another's
widths (docs/ARIADNE_SPEC.md `table:`, docs/ARIADNE.md §5.3 *Columns from state*).

**Open a run.** Activating a row (`on_activate`) opens it on the document's one world:
- an episode with a `log` → `replay_view` on that log; the transport, Stats and Ledger are the nav lab's own;
- a training → the scrubber on its history (`nav_lab_scrub.ari`), on the world the row names;
- the world: the reader resolves the id to a spec and the `SceneWorld` follows it (`follow_generated`), so the
  generated world is rebuilt locally, and its digest is checked against the one the run recorded (`scene.world.digest`).
  A mismatch is said in the World window and the run still plays.

**Where the collection comes from.** A `data:` entry with a new decoder, `as: nav_runs`, reads an index and what it
names from the store: a directory, an archive, a cvcpkg package or an https URL. So the same document reads a local
campaign natively and a published one in a browser, and a world crosses the wire as its id only. The host may also
set `runs.paths` (the CLI's `--runs`).

**Hosts.** `examples/ariadne/nav_runs/` (a C++ Ariadne host, like `nav_scrub`), and `python -m pycvc_gl.nav_lab runs
RUNS...`.

## 5. Extension points for applications

An application extends the reader without changing the base component:

- **Columns.** Its episodes' `metrics.<prefix>.*` are columns, filterable, groupable and aggregatable like any.
- **Per-tick data.** Its run logs add columns under its prefix: per agent (`columns.agent`), per arm
  (`columns.arm`), and two additions to `cvc.nav.run_log/v1`, both ignored by a reader that does not know them:
  - **`columns.pair`**: a value per ordered pair of agents per tick (`"pair":[arm][i][j][col]`), for anything
    between two agents: their distance, line of sight, a link's quality;
  - **events**: `{"event":{"tick":120,"end":480,"kind":"<prefix>.zone","at":[x,y,r],"data":{...}}}` lines, an
    interval or a marker, shown on the replay's timeline and on the map.
- **Windows.** The application's own components, in its own component path (`AppRuntime::add_component_path`), read
  the same state: `runs.sel` (what is selected), `play.t` (the play head) and the replay's `frame::poses`. Its windows
  sit beside the base ones and draw over the same world.
- **The base component never names an application.** What an application adds lives in its repository.

## 6. Shared world families (WF1–WF3)

**Today the families fork.** Two applications each keep `cvc.world_family/1` files of their own: one has `open`,
`lakes`, `town`, `city` and `shore` (600 m worlds), another has a `town` and a `dense` (800 m). The two `town` files are
different families under one name. Every family is identified by its content (its id), so moving a file changes
nothing about its worlds, but nothing lets two programs say "the same family" by name, and widening the set means
each program widens its own.

### 6.1 WF1: the families in libcvc, by name

- The family files live in `src/cvc/world/families/` and are **compiled in**: `world_family_named(name)`, and the
  `cvc:<name>` form wherever a family file is taken (`cvc terrain family cvc:town`, a split's or an index's family
  list). Compiled in, not searched for on disk, so every host (native, wasm, pycvc) finds the same bytes; a search
  path would bring back WORLD_IDENTITY's F4 (three hosts, three search orders).
- **A golden test pins each name to its id**, so a family's worlds never change under its name. A changed family is a
  new name.
- **The existing families move byte for byte**, so their ids and every member id stay the same; their programs switch
  to `cvc:<name>` after a libcvc release, at their own pace.
- **Splits stay with the program that trains or tests.** A split is a campaign's choice (which members it trains on,
  which it holds out, its sealed manifest); libcvc ships the family, and documents one convention for new splits:
  train 1–99,999, validation 100,000–199,999, test from 200,000 up, sealed by the campaign (WORLD_IDENTITY §7, Q6).
- `cvc terrain families` lists the names, ids and ranged parameters.

**Built (WF1).** `src/cvc/world/families/` holds the seven: `open`, `lakes`, `town`, `city`, `shore` (600 m) and
`town800`, `dense800` (800 m; the names Q3 proposes), byte for byte, every family and member id the one already
recorded (the table and their sources: that directory's `README.md`). `world_family_named`, `world_family_from_ref`,
`world_split_family` and `world_spec_params` are in `cvc/world/world_family.h` and `world_spec.h`; a split's `family`
may be `"cvc:<name>"`; pycvc's family functions take `"cvc:<name>"` for a family's text. The run collection's index
(`worlds.families`) still notes `cvc:` names as unresolved and reads params from the spec's JSON: RC1's reader moves
to `world_family_from_ref` and `world_spec_params` in its own change.

### 6.2 WF2: wider families, from the generator's existing parameters

Each axis the owner named, and the parameter it is drawn on:

| Axis | Parameter(s) | Proposed family (600 m unless said) | Ranged |
|---|---|---|---|
| relief | `amp_m`, `terrain` | `relief` | `amp_m` 10–120 by 10 |
| scale | `half_m` | `scale` | `half_m` 150–600 by 75 (300 m to 1.2 km worlds; generating a 1.2 km world takes seconds) |
| density | `buildings`, `city`, `preset` | `sprawl` (dry, flat, `urban`) | `buildings` 100–500 |
| water | `water_level_m`, `edge`, `preset` | `island` (`preset island`, `edge shore`) | `water_level_m` −2–4 by 1 |
| vegetation | `trees`, `tree_gen`, `rocks`, `preset` | `forest` (`preset forest`) | `trees` 200–1,500, `rocks` 20–200 |
| materials | `ontology`, `theme` | `ground` | `ontology` choice of the three |
| terrain kind | `preset` | `mixed` | `preset` choice of the five, `amp_m`, `buildings`, `water_level_m`, `trees` all ranged: the broad family to train on, beside the axis families to test by |

- **Each axis family varies one thing from one base**, so a held-out family isolates an axis; **`mixed` varies all
  of them**, so the reader's aggregates against each parameter (§3.2) have spread to work with.
- **Materials may not reach a navigator that reads only the occupancy grid**: the grid of `soft_vegetation` and
  `strict_water_mud` worlds is the default ontology's, cell for cell (measured in GRL-SNAM's
  `docs/learning-validation.md` §12.2). It matters to a material-aware policy, and to anything that reads the material
  raster. The family is still worth having for those; the reader's measured columns will show what moved.
- Every proposed family is checked before it ships: 32 members generated, the measured columns of §2.2 tabulated, so
  a family whose worlds do not actually differ along its axis is caught before anyone trains on it.

**Built (WF2), after the check.** Shipped: `relief`, `scale`, `sprawl`, `water`, `ground` and `mixed`, seeds 1–999,999
(the split convention of §6.1). The 32-member tables, and what each family's worlds measure, are in
`src/cvc/world/families/README.md`. What the check changed:

- **`sprawl`** ranges `buildings` 20–120, not 100–500. `buildings` is a cap on the lots the districts city's streets
  lay out (about one district per 600 m of side), so a flat 600 m world builds 104–188 whatever more it asks: asked
  100–500, 32 members built 100–188 (ρ +0.19); asked 20–120, every member builds what it asks.
- **`island` is not shipped; `water` is the water axis.** An island world is 83–90% sea at any water level from −2
  to 24 m. `water` is the axis families' base with `water_level_m` −4–4: water share 0.2–67%.
- **`forest` is not shipped.** Trees and foliage are render-only meshes (`role_render`): 200 or 1,500 trees change no
  nav grid cell, no raster cell and no collision body. Rocks move about 0.1% of the grid.
- **`ground`** ranges `merged_default` and `soft_vegetation` only. The ontology changes the raster's risk and nothing
  else (class, hardness, occupancy are the same cell for cell); `strict_water_mud` changes 2–5% of cells' risk on this
  base, `soft_vegetation` 62–79%.
- **`mixed`** ranges `amp_m`, `half_m`, `buildings` (20–160), `water_level_m` and `ontology`, not `preset` or `trees`:
  a preset in a spec is a label except `island`, and trees reach nothing a policy meets.

### 6.3 WF3: axes the generator does not have

Road density, relief roughness (octaves, persistence) and a choice of DEM regions are not `generated_world_params`.
Adding a parameter changes every spec's canonical bytes, and so **every existing world id**, because the canonical
form writes every effective parameter (WORLD_IDENTITY §2.2). Two ways:
- **(a)** a parameter added after version 2 is written into the canonical bytes only when it is not its default, so
  every existing id stays; or
- **(b)** a generator version bump, and every id changes once (§5's rule: one version per build).

(a) is proposed; it is the owner's call (Q5).

WF2's check found two more axes the generator does not give a navigator, which a WF3 parameter (or a change of what
the generator builds) would add:
- **vegetation that is met**: trees as obstacles in the collision world and the nav grid, or as a vegetation class in
  the material raster (today they are drawn only);
- **density past the lot supply**: more lots per district, or more districts per world, so `buildings` above about 130
  in a 600 m world is not a cap.

Each as a new parameter whose default is today's world ((a) above) changes no existing id or digest; each made by
changing what the generator builds for every world is a generator version bump (WORLD_IDENTITY.md §5), and every id
changes. The owner's call, with Q5.

## 7. Phases

| # | What | Where | Size | Needs |
|---|---|---|---|---|
| RC1 | **The format and the library**: `cvc.nav.runs/1`, `run_collection` (open, index, world columns, where, group, aggregate, contrast, trend, the seeded cluster bootstrap), the run log header's `world.id`/`world.spec`/`world.digest` and an exact seed, `read_training_history` keeping the header's world fields, `cvc nav runs index\|ls\|agg\|contrast\|measure`, pycvc. Tests: the bootstrap's numbers golden, a contrast pairs only on its keys, a directory of run logs and histories indexes with no producer change, an unresolved world is listed | libcvc | M | — |
| RC2 | **The component**, in three pieces: RC2a `table:` columns and cells from state (Q7, generic); RC2b `runs_view`, the view that writes every window's cells (Runs, By terrain, Map, Training, World) from the document's choices, and the `nav_runs` data decoder; RC2c `nav_lab_runs.ari`, `examples/ariadne/nav_runs` and `pycvc_gl.nav_lab runs`, after RC2a | libcvc | M | RC1 |
| RC3 | **Open a run**: replay and scrub on the common world from the row's id, digest checked | libcvc | S–M | RC2 |
| RC4 | **The run log's extension points**: `columns.pair`, events, drawn by replay (a link line between agents, a zone on the map, a span on the timeline). Schema fixed 2026-12-12 (additive: libcvc 4.0.16 reads such a log, skipping what it does not know): the header's `world` object carries `id`, `family`, `member`, `split`, `role`, `digest`, `spec`; `columns.pair` and a tick's `pair` as `[arm][i][j][col]`, null on the diagonal; `{"event": {tick, end, kind, arm, agent, at, label, data}}` lines anywhere after the header | libcvc | S–M | RC1 |
| RC5 | **The browser**: the gallery page reads a published collection over https; worlds rebuilt from ids | libcvc | S | RC2, RC3 |
| WF1 | **Families in libcvc by name**, the existing seven byte for byte, the golden name → id test, `cvc terrain families`, a public `world_spec_params` | libcvc | S | — |
| WF2 | **Wider families** (§6.2), each checked on 32 members | libcvc | S–M | WF1 |
| WF3 | **New generator parameters** (§6.3) | libcvc | M | the owner's Q5 |

**Order and parallel work.** RC1 and WF1 are independent and can run side by side, each in its own worktree (RC1 in
`cvc/nav` and the run log, WF1 in `cvc/world`; both add `cvc-cli` subcommands, in separate blocks). RC2
follows RC1; RC3 and RC4 can run side by side after RC2 (different files: RC3 the view's open path, RC4 the run log
and replay). WF2 follows WF1. An application's own producer (writing `cvc.nav.runs/1` from its trainer or harness) can
start once RC1's format is merged, before the component exists.

## 8. Questions for the owner

| # | Question | Proposed | Why it matters |
|---|---|---|---|
| Q1 | An index file, or scan only? | both: `cvc.nav.runs/1` as the format, and `index` writing it from existing run logs and histories | a scan cannot know a run's split, role or pairing keys; an index can |
| Q2 | Shared families compiled in, or installed files found on a path? | compiled in, by name | one set of bytes on every host, no search order |
| Q3 | Names for the two programs' families that collide (`town` twice) | the first program's five keep their names; the other's become `town800` and `dense800` | names are labels; ids are what count, and both keep theirs |
| Q4 | Splits with the family in libcvc, or with each program? | with each program; libcvc documents the convention | a split is a campaign's choice, and its sealed manifest lives outside any repository that trains on it |
| Q5 | New generator parameters: keep every existing id, or bump the version? | keep every id: a later parameter is written only when not its default | every recorded campaign names its worlds by id |
| Q6 | The interval's defaults | world-cluster bootstrap, 2,000 resamples, percentile; per-bin intervals shown unadjusted, with Holm-adjusted p-values and Bonferroni-wide intervals beside them | aggregates by terrain are many tests at once |
| Q7 | The Runs table's columns | **Answered 2026-12-12: columns from state.** `table:` gains `columns: {bind}` and `cells: {bind}`, a generic widget addition | the alternative, fixed slots, loses real column headers |

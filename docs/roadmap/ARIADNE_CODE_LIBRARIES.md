# Ariadne code libraries: namespaces, versioned packages and confined imports

*Design and plan, 2026-12-31. Code was read at master c4570a6f3, and the line numbers are from
there. Implementers re-check each one before editing. transfix/libcvc#2199 (`spawn` of a function)
and #2202 (`@name` path parameters) are open; what this says of them comes from their descriptions
and the state-exec-lang workstream's notes, and is marked so. Nothing here was built. Two probes
were run (section 15). Where a claim rests on reading alone, or on another project's
documentation, it says so, and section 14 lists what is unverified.*

*Revised 2027-01-01 after Joe's first review. He asked for imports by name, with no file
extension, from a library path of several directories that flags, the environment and a live
state setting give. A library kept elsewhere is still imported by a path relative to the importer.
Sections 6.2 and 6.3 now say so, and LIB-Q17 to LIB-Q19 asked about the details. The same day he
answered LIB-Q19: a document names its own directories with `library_path:`, and the working
directory is never searched. He kept two uses of it, neither a search: a relative `--lib-path` or
`CVC_ARIADNE_LIB_PATH` entry is made absolute against it once, at start (6.3), and a relative path
in text with no file resolves against it (6.2). Section 12's other questions are open.*

## 0. What is asked

Joe asked whether clew and DSL code can be split into libraries and packages that a running
program refers to, bringing their calls into the running set with sandboxing.

On master the answer is: partly, for `.ari` documents only, and without namespaces, versions or
confinement.

- A document's `import:` merges libraries' `units:` and `functions:` into it at load time. All
  names share one namespace, and when two define the same name the later wins with a warning.
- A document's `load:` and `mounts:` give isolated modules, with their own scope, grants and
  imports. A module is an application, though, not a library: it shares functions only when its
  mount grants the parent's to it.
- A plain clew script under `cvc exec` can't import anything.
- Nothing imports at run time. `cvcpkg://` serves data, not code: an `import:` of one is skipped
  with a warning.
- An imported function runs with all of its importer's authority.

This document decides the module system before anyone builds it. It covers how a large clew
project splits into libraries and versioned packages, and how a running program brings a
library's functions in, with what authority. No code is written here.

The project's rules hold throughout:

- no singletons: the library table, the caches and the keys belong to the app (`cvc::app`), and
  multi-app tests prove it;
- data lives on the state tree: a library holds code, never state;
- a sandbox never widens: what a library gets is bounded by what its importer holds;
- clew and s-expressions stay one language: each form reads, prints, runs, snapshots and reports
  coverage the same way in both.

## 1. The answer in one screen

- **A library is a file of definitions.** It is an `.ari` document's `functions:`, as today, or
  a `.clew` or `.sx` file whose top level only defines (`defun`, `defclass`, `<-` of a constant).
  An optional `library` form at its head says what it exports and what it needs:

  ```clew
  ; lib/geo.clew
  library geo
    export area ring-area
    requires state.read

  defun area (r)
    3.14159 * r * r

  defun ring-area (@at)
    outer <- area (ref at "outer")
    inner <- area (ref at "inner")
    outer - inner
  ```

- **An import names a library, or gives its file.**
  - `import geo` finds the library `geo` on the app's library path. That is the first directory
    there that holds `geo.clew`, `geo.sx` or `geo.ari`.
  - `import rings "shapes/rings"` reads that file instead, relative to the file the form is in.
    The extension is optional here too.
  - Either binds qualified names, `geo.area` and `rings.area`, in the importer. `only` binds bare
    names as well.
  - In a document's `import:`, the same are `{lib: geo}` and `{uri: shapes/rings, as: rings}`.
  - Dotted names are already the standard library's convention (`string.length`, `math.sqrt`), so
    the reader, the printer and `ari fmt` need nothing new.

  ```clew
  import geo
  import rings "shapes/rings"
  import units "cvcpkg://cvc/units@2.1.0+cvc.1/units.clew"
    only to-metres
  print (geo.area 2)
  print (to-metres 3 "ft")
  ```

- **The library path is a list of directories on the state tree,** at
  `sys.ariadne.libraries.path`.
  - At start the host fills it from `--lib-path DIR` flags, then `CVC_ARIADNE_LIB_PATH`, then the
    `lib/` directory under each component directory, where installed packages go.
  - Each import by name reads it when it runs, so a change takes effect at the next import.
  - No document can write it (§7.3); the host, an operator and a `cvc exec` program can.
  - A document may put directories of its own first, with `library_path: [lib]`. The working
    directory is never searched (LIB-Q19, decided).

- **One instance per app.** The app's library table reads each library once and runs its
  definitions once, in a scope of its own, then freezes that scope as the standard library's is.
  Every program, process and exec group of the app shares it. Today every program of a document
  runs every imported `defun` again, ahead of its own first form.
- **Lexical, not merged.** A library's functions see the library's own names and imports, never
  the importer's. Two libraries may both define `num`, and neither sees the other's.
- **Authority is granted, and bounded.** A library gets what its `requires` asks for, of what its
  import grants, of what the calling program holds.
  - Grants are verb families (`state.read`, `state`, `messages`, `processes`, `data`, ...) and the
    existing grant tokens (`proc.run`, `net.origin`, ...).
  - Without `grants:`, an import grants what the library asks for from `core`, `state.read`,
    `state` and `messages`. Anything else must be named.
  - A call to a verb the library was not granted is a `PermissionError` that names the library and
    its import, and `has?` answers for the library.
- **Code runs in the caller's process.** A library function runs in the calling program's process,
  in its scope, on its channels and under its limits. State paths and `@path` parameters resolve
  under the caller's root, as #2202 has it. Isolation in a separate process stays `load:`'s job.
- **Run-time import.** The same `import` form anywhere else runs when it is reached. The process
  waits while the library loads, or not at all when the app's table has it, and the names are
  bound in the process's top-level scope. In a mount it needs a new grant token, `code.import`.
  The outermost local document and `cvc exec` hold it.
- **Versioned packages come from cvcpkg.** A code package is a `platform: any` cvcpkg package, as
  ariadne-components is.
  - **Installed** into a project's prefix, its libraries are found by name: `import cvc.geo`
    finds `lib/cvc/geo/geo.clew`. cvcpkg resolves the versions, writes the lockfile with each
    archive's sha256, and verifies the prefix. An import may state a `version:` range, which
    libcvc checks against that lockfile.
  - **Fetched at run time**, a library is `cvcpkg://ORG/NAME@VERSION/FILE`, with an exact
    version. Published variants are immutable, and the registry's sha256 checks the archive, as
    for scene data today. An optional `sha256:` pins the file further.
  - libcvc keeps no lock format of its own.
- **The lint sees through imports.** Each library is summarised once: which `@` parameters of each
  export reach a `msg-*` verb. The importer's channel lint (#2202's `static_channel_refs`) looks
  `geo.relay` up in those summaries, so `geo.relay @p.in @p.up` lints as a local `relay` does.
  A library should take its channels as `@` parameters. A literal channel in a library must be
  declared by each importer, as today.
- **Snapshots carry libraries by hash.** A snapshot writes each library instance its process
  reaches once: its canonical URI, its text's sha256, its text and its grants. A restore shares an
  identical instance, or builds one under the restorer's authority, which is never more than the
  snapshot had. `spawn` of a function (#2199) and the ari-to-ari move use the same codec.
- **Nothing changes for today's documents.** An `import:` entry with neither `lib:` nor `as:`
  merges as it does now, with its importer's full authority. The 23 component files that import
  keep working. Moving them to instance imports is a later, reviewed change.
- **Size.** LIB-1 to LIB-9 are 43-64 engineer-days (section 13). Namespaced, confined libraries
  of local files, found by name or by path, in documents and scripts, are LIB-1 to LIB-4: 20-30.

## 2. What exists

### 2.1 `import:` and `functions:`: a textual merge

- `import:` is read in load step 6 (ARIADNE_SPEC.md §4.1, §4.4 and §8.2). Each entry is a URI, or
  `{uri, optional}`. For each, `process_imports` (`loader.cpp:4525`) does this:
  1. resolves the URI against the importing file's directory;
  2. parses it as YAML;
  3. skips a `test_only` library outside a test run;
  4. reads its clew fields and checks its schema;
  5. recurses into its own imports;
  6. merges its `units:`, then its `functions:`.
- A repeat or a cycle is read once (the canonical set `ctx.imported`). Imports nest at most 32
  deep, and at most 4096 libraries are read (`kMaxImportDepth`, `kMaxImports`,
  `loader.cpp:4279-4280`).
- `parse_functions` (`loader.cpp:4338`) keeps only `(defun name (params) body...)` forms, as their
  source text. `add_functions` (`:4382`) puts them in one list. A name defined again replaces the
  earlier one, with a warning when both are imported. A document's own function replaces an
  imported one silently.
- The list becomes a `FunctionScope` (`inc/cvc/ariadne/widget.h:326-338`): the definitions and a
  **prelude**, their source texts joined. A program runs with the prelude put in front of its text:
  `init:` does (`app_runtime.cpp:1904-1906`), and so do a sandboxed application's programs
  (`sandbox_programs.cpp:483`, `prelude + source`). So every program of a document reads and runs
  every imported `defun` before its own first form. No parse cache was found: it was searched for
  by name, not measured.
- A library's `meta:` gates nothing. Only its `import:`, `units:`, `functions:` and
  `meta.test_only` are read (§2.3), so `min_libcvc` is not checked, and `meta.version` is
  provenance only (§8.1).
- As a result, an imported function is text in the importer's programs:
  - it sees the importer's other functions and variables;
  - it runs with every verb the importer's program has;
  - two libraries' `num` collide.

### 2.2 `load:` and `mounts:`: modules, not libraries

- `load:` mounts a fragment as an isolated module (§4.4). It has its own parse, units and base
  directory, its own scope `includes.<id>`, `grants:` and `deny:`, an `argv:`, and its own imports.
- A module reaches nothing of its parent's state except the `link:` holes and `channels:` its
  mount grants (§7.3). It holds a grant token only when its `requires:` asks for it and its mount
  grants it. A grant never widens down the tree.
- A mount's `functions:` grants the parent's functions to the module, by name or `*`
  (`grant_functions`, `loader.cpp:4404`). Each comes with the parent's functions it calls,
  transitively, found by `free_heads` over its source.
- `mounts:` slots open entries at run time (§4.4, *Principals*). Each has its own version gate,
  `requires:` check and principal (`local`, `file:` or `remote:`), and may have its own OS process,
  a consent sheet and a checked publisher signature.
- So the machinery for authority exists, but for applications. A module is a scope with widgets
  and state, not a set of functions that another program calls.

### 2.3 URIs: `cvc://` and `cvcpkg://`

- A reference with `://` names its scheme, and a relative path resolves against the referring file
  (§4.4, *URIs*). The app's URI table (`uri.cpp`) has these schemes:
  - `file`, built in;
  - `cvc://`, which searches, in order: `CVC_ARIADNE_PATH`, the host's `--component-path`
    directories (`host_cli.cpp:211`), the install's directory, the compiled-in data directory and
    the working directory (`cvc_uri_search_dirs`, `uri.cpp:396`);
  - `state://` and `http(s)://`, when a host registers them.
- **The `cvc://` search list is fixed at start.** `register_cvc_uri_handler` copies it when the
  handler is registered (`uri.cpp:410-411`), so the environment is read once, and nothing of the
  list is on the state tree. A path that is found nowhere names every directory searched
  (`uri.cpp:441-444`). Two settings on the tree are read when they are used, though:
  `sys.data.cvcpkg.registry` at each fetch (`registry_url`, `data.cpp:934`), and the resolver's
  byte caps whenever the host syncs them (`sync_resolver_caps_from_state`, `uri_state.cpp:169`).
- **A `cvc://` path is refused the same way everywhere.** Its separator is `/` or `\` on every
  platform, and a leading separator, a `:` or a `..` segment refuses it (`cvc_path_escapes`,
  `uri.cpp:380`).
- `cvcpkg://ORG/NAME[@VERSION]/PATH` names a file in a cvcpkg data package, which a scene node's
  files may use (§9.3). `scene_package_ref` (`scene_geometry.cpp:159`) splits it, and the data
  store fetches the package. `fetch_cvcpkg` (`data.cpp:949`) asks the registry for the newest
  noarch build, or the given version, then checks the archive's size and sha256 and caches it by
  its hash. The registry is `sys.data.cvcpkg.registry`, else `CVCPKG_URL`, else
  `https://cvcpkg.org` (`data.cpp:934`).
- **`import:` does not accept `cvcpkg://`.** No `cvcpkg` handler is in the URI table, so such an
  import is skipped (`uri.cpp:466-473`). `ari check` on a document that imports
  `cvcpkg://cvc/geo@1.0.0/geo.ari` warns as follows and loads without it (probe 1, section 15):

  ```
  ari: warning: ari: import 'cvcpkg://cvc/geo@1.0.0/geo.ari' could not be resolved: ari: no
  handler for URI scheme 'cvcpkg' (register one via register_uri_handler)
  ```

- A sandboxed document may read `cvc://` and `cvcpkg://` URIs (`sandbox.cpp:227`). A file in a
  `cvcpkg://` package skips the sandbox's format check, since the registry's SHA-256 checks it
  (§11.1).

### 2.4 The standard library: frozen scopes

- `string`, `bytes`, `math` and `collections` are C++ modules of natives in a `stdlib_registry`
  (STATE_EXEC_DEVELOPER_GUIDE.md §11). `stdlib_registry::make_scope()` builds a scope of them, and
  `make_default_environment()` links one as its outer scope. Every name carries its module's
  prefix (`string.length`), so none clashes with a built-in.
- The shared scope is **frozen** (`environment::frozen`, `types.h:381-384`). `set` and `defun`
  never write it, and a program that binds one of its names shadows it in its own scope.
  `frozen_builtins(app)` (`builtins.h:57`) is the app's frozen default environment. It is built
  once per app and shared by the app's exec groups on any thread; two apps never share one.
- The heap count and the isolation walk leave frozen scopes out (`heap.cpp:42-50`). A frozen scope
  is never garbage and belongs to no process, so sharing one never refuses a snapshot as
  `"shared"`.
- Downstream C++ can `register_function()` into a registry of its own and
  `import_module(name, env[, names])`. The DSL has nothing like it.

### 2.5 A plain script under `cvc exec`

- `cmd_exec` (`src/cvc-cli/main.cpp:3340`) reads the file whole (`:3406`) and builds a default
  environment with the state intrinsics (`:3478`), and `proc-run` when a flag allows a program.
  Then it runs the text (`:3500`).
- Nothing reads another file. A script that starts `import geo "geo.clew"` fails with
  `cvc exec: NameError: unknown function or special form: import` (probe 2). `(eval (parse text
  "clew"))` runs text that a program already holds, but a script has no verb that reads a file of
  code.
- Two open PRs touch scripts: #2200 gives them `argv` and `parse-args`, and #2199 lets `spawn`
  take a function.

### 2.6 The channel lint and `@path` parameters

- When a document has a `channels:` block, load step 11 checks every program of the document,
  `functions:` included (`lint_channels`, `loader.cpp:8051`). So **imported functions are linted
  against their importer's channels**, and a library that sends on a literal channel makes each
  importer declare it.
- On master the lint reads only each program's first top-level form (`refs_from_script`,
  `loader.cpp:8024`, calls `se::parse`). `functions:` is split per `defun`, so it is not affected.
  This is finding 1 of the state-exec-lang workstream's `at-paths-validation.md`.
- #2202 (open; from its description) adds `@name` parameters. In a call that names the function,
  `@a.b` is passed as the path `"a.b"`.
  - The mark is `closure::path_params`. It travels with the closure value, and the snapshot codec
    writes it.
  - `se::static_channel_refs(programs)` becomes the one reader of static channels. It takes each
    `msg-*` verb's literal first argument, and each literal argument of a defun's `@` parameter that
    reaches a `msg-*` verb, followed to a fixed point over a table of defuns keyed by name.
  - The Runtime's isolation check moves onto the same reader. The validation's asks for the PR,
    the first-form fix there (P1) among them, were made in it (state-exec-lang's TODO.md).

### 2.7 Snapshots and `spawn` of a function

- A snapshot keeps the stack, the variables, user classes, range loops, the park, watches and
  signal handlers (STATE_EXEC_DEVELOPER_GUIDE.md §9). A closure is written with every scope it
  captured. A native is written as `__native__` (`state_value_codec.cpp:948-951`) and bound again,
  by name, from the restorer's natives; one that the restorer's children lack is left unbound.
- A restore takes nothing its restorer lacks (`restore_env::admit`). The restored process gets the
  restorer's identity, natives and chroot, and each limit is the lower of the two.
- #2199 (open; from the notes on it) copies a function, the scopes it captured and its arguments
  into a child, as `snapshot` copies a process. It refuses `"unwritable"`, `"too big"` and, for
  isolated children, `"authority"` (a native held as a value).
- So an imported function survives a snapshot today as a copy of its closure. Two things are
  missing:
  - where it came from (the library, its version, its hash), so a restore can check it or share
    it;
  - the authority it was imported with.

### 2.8 What the shipped libraries do today

There are 112 `.ari` files under `src/cvc/ariadne/components/`. 23 import others, and 21 have
`functions:`, with 245 `defun`s between them.

- No name is defined twice. Each file prefixes its own by hand (`table-`, `call-`, `rcsb-`,
  `processes-`, `shell-`, `exec-console-` and so on), which is a namespace kept by convention.
- The same helpers are written again under each prefix. `exec-console-num`, `processes-num` and
  `state-inspector-num` are the same three lines, and so are `dock-num` and `rcsb-num`.
- A rough scan of their `functions:` blocks (a regular expression, not a parse) found these calls:
  - state verbs: all 21;
  - data verbs (`data-load`, `data-put`): 11;
  - the network (`http-get`): 2;
  - processes (`spawn`, `kill`): 2;
  - `proc-run`: none.
- The blocks hold 134 KB of text in all; the largest is `call.ari`'s, at 15 KB.

### 2.9 Packages in cvcpkg

- A recipe with `build: {build_type_independent: true, matrix: [{platform: any}]}` makes one
  noarch package for every platform. ariadne-components (cy-pca/ariadne-components) ships `.ari`
  components that way. They install under
  `share/libcvc/ariadne/components/ariadne-components/`, and a host reaches them as
  `cvc://components/ariadne-components/<name>.ari`. Its recipe's runtime dependencies carry ranges
  (`arigl >=4.0.21`).
- Published variants are immutable, so an exact version (`name==1.2.3+cvc.1`) names exact bytes. A
  yank removes a variant from the catalog, exact pins included (cvcpkg's
  `docs/release-channels.md`).
- `cvcpkg install` writes `<prefix>/share/libcvc-deps/lockfile.yaml` (`src/cvcpkg/lockfile.py`,
  schema 2). It holds the catalog's revision and sha256, and for each bundle its exact version,
  sha256, size and archive URL. `cvcpkg verify --prefix` checks the prefix against it.
- The registry lists every version of a package (`GET /v1/packages/{name}`). A variant may carry an
  Ed25519 signature and its key's fingerprint (cvcpkg's `docs/api-reference.md`).
- Three things are missing: there is no code package yet, nothing asks for a range at run time, and
  libcvc reads no cvcpkg lockfile.

## 3. Requirements

1. **Split a project.** A project of many files (several libraries, documents and scripts) shares
   functions without copying them, in both dialects.
2. **Names don't collide.** Two libraries may use the same name, and an importer chooses how it
   refers to each.
3. **Libraries by name.** `import geo` finds a library on a path of several directories, which
   flags, the environment and a live state setting give, with no file extension written. A
   library kept elsewhere is imported by its path, relative to the importer, also without its
   extension.
4. **Scripts too.** A `.clew` or `.sx` script under `cvc exec` imports as a document does.
5. **Versions.** A library can be published as a versioned package. A project says which versions
   it takes, reproducibly, with the bytes checked.
6. **Confinement.** A library runs with no more than it was granted, and never more than its caller
   holds. A sandboxed document's imports are sandboxed.
7. **At run time.** A running program can bring a library in, with the same checks.
8. **The tools see through imports.** The channel lint, the `requires:` scan, `@path` parameters,
   coverage and error positions work for imported functions.
9. **Processes move with their libraries.** Snapshots, restores, moves and `spawn` of a function
   keep working, and never widen what a process may do.
10. **Printing is unchanged.** `ari fmt`, `cvc exec --print` and `unparse` read and write an import
    as any other form.
11. **Nothing breaks.** Today's `import:` keeps its meaning.
12. **The project's rules.** No singletons, state on the tree, and browser and WASI builds either
    work or say why not.

## 4. Prior art: Python, Node, Racket and Guile

From each project's documentation, and checked on the web on 2026-12-31 where section 15 says so.

| | Python | Node | Racket | Guile |
|---|---|---|---|---|
| **Unit** | a `.py` file, or a package directory | a file; a package is a directory with `package.json` | a file (`#lang`) or a `module` form | a `define-module` file on `%load-path` |
| **How names arrive** | a module object: `import geo`, `import geo as g`, `from geo import area` | ESM `import * as g`, `import {area}`; CommonJS `require` returns an object | `(require "geo.rkt")` binds what it provides; `prefix-in`, `only-in`, `rename-in`, `except-in` | `#:use-module` with `#:select`, `#:prefix`, `#:renamer`, `#:hide` |
| **Exports** | every name; `_name` by convention; `__all__` only for `import *` | ESM `export`; `package.json`'s `exports` map hides the files it does not list | `provide` only, optionally with contracts | `#:export`, `#:re-export` |
| **Instances** | run once per interpreter, cached in `sys.modules`, which is process-wide | once per realm; `require.cache` | once per namespace, compiled ahead | once per module name; a compiled `.go` cache |
| **Top level** | any code, run at the first import | any code (ESM allows a top-level `await`) | definitions and expressions, run when instantiated; macro time is a separate phase | any code |
| **At run time** | the `import` statement runs when reached; `importlib.import_module`, `reload` | `import()` returns a promise; `require()` is synchronous | `dynamic-require`, `module->namespace` | `(use-modules ...)` anywhere, `resolve-module` |
| **Versions** | none in the language; pip and PyPI | semver ranges in `package.json`; several versions of a package coexist in one program | `raco pkg` catalogs; a dependency may state a minimum version | none in practice; Guix pins everything |
| **Lock and integrity** | `pylock.toml` (PEP 751), with a hash per file | `package-lock.json`, with an SRI hash per package | checksums of installed packages | Guix's content-addressed store |
| **Search path** | `sys.path`: the script's directory, `PYTHONPATH`, then the installation's; `-P` and `PYTHONSAFEPATH` (3.11) leave the script's directory out | `node_modules` in each directory up from the importing file, then `NODE_PATH`; a file is `./geo` | collection paths (`PLTCOLLECTS`, `-S`): `(require geo/area)` is a library there, `(require "area.rkt")` a file beside the importer | `%load-path`, from `GUILE_LOAD_PATH` and `-L DIR` |
| **Extension** | implied | CommonJS tries `.js`, `.json`, `.node`, then a directory's `package.json` `main` or `index.js`; ESM needs the full name | implied `.rkt` for a library, written for a file; a bare collection is its `main.rkt` | `%load-extensions` (`.scm` and none) |
| **Confining one module** | none: a module has the interpreter's authority | none per module. The permission model (`--permission`, stable) is process-wide, and its documentation says it is not a sandbox against malicious code. Per-module policy manifests (`--experimental-policy`) were removed in 2024 | `racket/sandbox`'s evaluators: a language and the requires allowed, a security guard for files and the network, time and memory limits | `(ice-9 sandbox)`: `eval-in-sandbox` with an allow-list of bindings (`all-pure-bindings` by default), and time and allocation limits |

Beyond the four:

- **LavaMoat** (JavaScript) puts each package in a compartment with a policy (`policy.json`) that
  lists the globals and built-in modules the package may touch. That is authority per package,
  which Node itself lacks.
- **Deno** imports by versioned URL and records hashes in `deno.lock`. Its permissions are
  process-wide.

What libcvc takes:

- From Racket and Guile: a library is a set of definitions with its own namespace, and the
  importer picks a prefix, a subset or a rename. From Racket also: cycles are refused, and a
  symbol names a library on the search path while a string names a file beside the importer.
- From Guile: the search path comes from a flag (`-L`) and an environment variable, and the
  extension is found, not written.
- From Guile's sandbox and from LavaMoat: authority as an allow-list of bindings per library, not
  per process.
- From Python: the import form also runs at run time, and a cache makes a second import free. Not
  its process-wide cache, though: libcvc's belongs to the app.
- From npm and Python packaging: versions, locks and hashes belong to the package manager, not the
  language. For libcvc that is cvcpkg.
- From Node's `exports` map: a library says what it exports.

What libcvc leaves:

- several versions of one package in one document's graph (Node);
- the script's directory on the path by default (Python, which added `-P` to leave it out);
- names looked up again from each file's directory upward (Node's `node_modules`);
- a top level that acts (Python, Node);
- module objects as values (Python), for now: option C below.

## 5. Options

### 5.1 How a library's names reach a program

- **A. The textual merge, with prefixes.** `import: {uri, prefix: geo-}` renames each `defun` as
  it is merged. It is cheap (2-3 days), but it has these problems:
  - the renaming has to reach every call inside the library, and it misses a name built at run
    time or passed to `apply`;
  - the library still sees the importer's names and runs with its authority;
  - every program still reads the whole prelude.
- **B. Library instances, with names bound qualified and the code run in the caller's process**
  (recommended). Each library is read, and its definitions run, once per app, in a frozen scope of
  its own. The importer gets `geo.area` bound to the closure, and the closure's scope is the
  library's. This is Racket's and Guile's model, built on the standard library's frozen scopes.
- **C. Modules as values.** `(<- g (import "lib/geo.clew"))` gives a value holding the exports. It
  needs a new kind of value, or a dict of closures. It also needs a call whose head is not a
  symbol, which is a `TypeError` today (§11.1), so a call would be `apply g["area"] (list 2)`. It
  composes with B later (a library value as the dict of an instance's exports), and is not needed
  first.
- **D. A library as a service.** The library runs as a mounted module, in its own process and
  scope, and each call is a message. This is the strongest isolation: its own state and its own
  budget. But every call is a round trip, and asynchronous. `load:` and channels already give it.
  It stays the answer for code that must hold state or authority apart; it is not the library
  mechanism.

### 5.2 Where a library's authority comes from

- **All of the importer's**, as today. Nothing to build, and no confinement.
- **An allow-list per library** (recommended). The library's scope reaches only the verbs its
  import grants, of those the calling program holds. The code still runs in the caller's process,
  and state verbs act in the caller's scope.
- **A process per library** (option D). Full isolation, at a message per call.

### 5.3 Where packages come from

- **P1. Installed** into a prefix by cvcpkg, and reached as `cvc://`. This exists for
  ariadne-components; the versions, the lock and the integrity checks are cvcpkg's.
- **P2. Fetched at run time** by a versioned `cvcpkg://` URI. This exists for scene data, with the
  registry's sha256 and a cache by hash.
- **P3. Vendored**: the library files copied into the project. This works today, with no versions.

Recommended: P1 and P2, both through cvcpkg. P3 stays allowed.

### 5.4 How an import finds its library

- **N1. A path or a URI only.** This was the first draft: `import geo "lib/geo.clew"`. It is
  explicit, but every importer writes where the library lives, and moving a library means
  editing every importer.
- **N2. A name on a library path, and a path for a file kept elsewhere** (recommended, as Joe
  asked). `import geo` searches the path's directories in order, and `import geo "lib/geo"` reads
  that file. The path is a setting of the app's, and the extension is found, not written. This is
  Racket's split between a collection path and a string, and Guile's `%load-path`.
- **N3. Names searched upward from each file** (Node's `node_modules`). Each project brings its
  own, but what a name finds depends on where the importing file sits, which a reader of one
  document can't see.
- **N4. A manifest that maps names to files or packages** (an import map). It is explicit, but it
  is one more file format, and LIB-Q8 leaves versions and locks to cvcpkg.

## 6. The design (recommended)

### 6.1 A library

- **A library is a file whose top level only defines.** Its top level may hold:
  - `defun` and `defclass`;
  - `<-` of a name to a constant: a literal, or an expression of core built-ins and the standard
    library over constants;
  - `import` forms, for its own imports;
  - at most one `library` form, first.

  Any other top-level form refuses the library, naming the form and its line: a library's top
  level defines, it does not act. So reading a library twice gives the same as reading it once,
  and its scope can be frozen.
- **Its formats:**
  - a `.clew` file, read as clew, or a `.sx` file or any other name, read as s-expressions, as
    `cvc exec` decides today;
  - an `.ari` document: its `functions:`, its `units:` and its own `import:`, as today. An
    `exports:` key and its `requires:` are read too; today a library's `requires:` is ignored
    (§2.3).
- **The `library` form.** This is `(library geo (export area ring-area) (requires state.read))`:

  ```clew
  library geo
    export area ring-area
    requires state.read (optional net)
  ```

  - `export` lists the names importers may use. Without it, every top-level name is exported
    (LIB-Q5).
  - `requires` lists the grants (6.6) the library needs. `(optional g)` marks one it can do
    without; it asks `(has? ...)` before using it.
  - The name appears in messages and coverage. The importer's alias is what programs write.
- **A library holds no state.** Its top-level names are frozen once it is read. A function that
  needs to remember something writes the state tree, in its caller's scope, or takes a path.

### 6.2 Importing

An import names a library, which the library path finds (6.3), or gives a library's file or URI,
relative to the importer. A name never resolves against the importer's directory, and a path
never searches the library path.

**In an `.ari` document,** `import:` entries gain keys:

```yaml
library_path: [lib]                         # optional: searched first, for this document (6.3)
import:
  - cvc://components/paged_table.ari        # as today: merged into the one namespace
  - lib: geo                                # the library geo, on the path: geo.area
  - lib: cvc.routes
    as: r                                   # r.shortest, not routes.shortest
  - uri: shapes/rings                       # a file of this project's: shapes/rings.clew
    as: rings
  - lib: pipes
    only: [relay]                           # pipes.relay, and relay
    grants: [messages]
  - uri: cvcpkg://cvc/units@2.1.0+cvc.1/units.clew
    as: units
    sha256: 9f2c...                         # optional: the library file's hash
```

- `lib:` names a library on the path, and `uri:` gives a file or a URI. An entry has one of the
  two.
- `as:` is the alias. With `lib:` it defaults to the name's last segment, so `cvc.routes` is bound
  as `routes`. With `uri:` it is required, and it is what makes the entry an instance import: an
  entry with `uri:` and no `as:` merges as today (section 10).
- The extension may be left out of `uri:` (6.3).
- `only:` also binds the names it lists bare. `rename: {from: to}` binds a name under another bare
  name.
- `grants:` and `deny:` work as a `load:` site's do (6.6), and `optional:` as today.
- `version:` is a range, for an installed package (6.8). `sha256:` is the library file's hash.

**In a script, and in any program text,** `import` is a form:

```clew
import geo
import r cvc.routes
import rings "shapes/rings"
import pipes
  only relay
  grants messages
import units "cvcpkg://cvc/units@2.1.0+cvc.1/units.clew"
```

- The form is `(import NAME CLAUSE...)` or `(import ALIAS SOURCE CLAUSE...)`:
  - `(import geo)` imports the library `geo` from the path, bound as `geo`. `(import cvc.routes)`
    binds it as `routes`, its last segment.
  - `(import r cvc.routes)` has a symbol as its source: a library name, bound as `r`.
  - `(import rings "shapes/rings")` has a string as its source: a file or a URI, bound as `rings`.
- The clauses are `(only NAME...)`, `(rename FROM TO)`, `(grants G...)`, `(deny G...)`,
  `(version RANGE)`, `(sha256 HEX)` and `(optional)`. The alias and the names are symbols.
- **At the head** of a script or a library file, before any other form, imports are **static**.
  The host reads them before the program starts, as it reads a document's `import:` in load step
  6. A failure refuses the script (`cvc exec` exits 1, naming the import) or the library. The
  lint, the `requires:` scan and coverage see them.
- **Anywhere else** an `import` is a run-time import (6.7). That includes after another form,
  inside a function, and in any of a document's programs; a document's static imports are its
  `import:` block.
- A relative path resolves against the file the form is written in: the script's or the
  library's, or, for a document's program, the document's. Text with no file (`cvc exec -e`,
  `(eval (parse ...))`) resolves against the working directory, as `load_string` does. That is a
  path its writer gave, not a search of the library path, so LIB-Q19 leaves it (decided by Joe,
  2027-01-01).
- A library imports its own siblings best by path (`import routes "routes"`), which holds wherever
  the library is installed, and other packages' libraries by name.

### 6.3 The library path

- **What it is.** An ordered list of directories at `sys.ariadne.libraries.path` on the app's state
  tree. It is written as `state-set-tree` writes a list: one child per directory, `.0`, `.1` and
  on, and the node holds the count (§11.5). Each app has its own, so two apps in one process may
  search different directories. LIB-1's multi-app test gives two apps two paths.
- **How it is filled at start.** Before the first document loads, the host writes, in this order:
  1. each `--lib-path DIR`, in the order given. This is a new flag of the hosts' shared options,
     beside `--component-path` (`host_cli.cpp:211`), so `ari`, `ari check`, `ari test`, `arigl`
     and `arisrv` have it. `cvc exec` has it too, and pycvc's `Exec` takes a `lib_path` list.
  2. each entry of `CVC_ARIADNE_LIB_PATH`, split as `CVC_ARIADNE_PATH` is: on `;` on Windows and
     `:` elsewhere, with empty entries dropped (`split_env_list`, `uri.cpp:320`);
  3. `lib/` under each component directory of `cvc_uri_search_dirs`, except the working
     directory: `CVC_ARIADNE_PATH`'s, `--component-path`'s, the install's and the compiled-in
     data directory's. Installed code packages are there (6.8). The browser build's is its
     embedded component library's `lib/`.

  The host writes each directory as an absolute path. A relative `--lib-path` or
  `CVC_ARIADNE_LIB_PATH` entry is made absolute once, at start, against the working directory, as
  any command-line path is: whoever started the host named it (decided by Joe, 2027-01-01). So
  `cvc exec --lib-path lib` means `./lib`. One that does not exist is kept, and skipped when
  searched. An entry written later must be absolute too. A relative one is skipped when searched,
  and `ari lib path` flags it, so no lookup depends on the directory a host was started in
  (LIB-Q19).
- **Read at each lookup, so it is live.** The resolver reads the node each time it looks a name
  up: at load for a document's `import:` and a script's head, and when a run-time import runs.
  A change takes effect at the next import, as a change to `sys.data.cvcpkg.registry` does at the
  next fetch (2.3). Unlike `cvc://`'s list, nothing is copied at start.
  - A change does not touch what is already bound: a program's `geo` stays the instance it
    imported until its document reloads, and a reload looks every name up again.
  - The path can be emptied. Every import by name then refuses, saying the path is empty.
- **Who may change it.** `sys` is at the application's root, and a document's programs are
  confined to their scopes, with no leading `/` (§7.3). So no document, mount or sandboxed
  program can write the path. The host can, and so can an operator through the host's state
  tools, and a `cvc exec` program, whose scope is the root (unverified, section 14). A host that
  lets clients write its state tree refuses their writes under `sys.ariadne.libraries` (LIB-S8).
  Whoever writes the path chooses the code behind every import by name, which is why it is the
  host's.
- **A document's own directories** (LIB-Q19, decided 2027-01-01).
  - A document may list directories of its own, relative to itself, in `library_path:`. They are
    searched before the app's path, for the document's import graph (its imports, and theirs), and
    for no other document.
  - In a sandboxed document each must stay inside the document's directory (no `..`, not
    absolute), and the files found pass `sandbox_uri_refusal` as a relative import does.
  - A mount's graph uses its own document's `library_path:`.
  - A script has no such key. It uses `--lib-path`, the environment, or a path.
- **The working directory is never on the path** (LIB-Q19). Python put the script's directory
  first, then added `-P` and `PYTHONSAFEPATH` (3.11) to leave it out. A name should not find other
  code because a host was started somewhere else.
  - Nor is the document's own directory, or the script's. A document that wants its directory
    searched says so, with `library_path: [.]`; a script passes `--lib-path`.
- **Finding a name.** A name is a dotted symbol, `geo` or `cvc.geo.rings`. Each segment is a
  letter, then letters, digits, `_` and `-`; any other segment refuses the import, naming it. For
  `a.b.c`, each directory `D` of the path is searched in order, for:
  1. `D/a/b/c.clew`, `D/a/b/c.sx` and `D/a/b/c.ari`;
  2. `D/a/b/c/c.clew`, `D/a/b/c/c.sx` and `D/a/b/c/c.ari`: a directory's own library, as a
     package installs one (6.8, LIB-Q18).

  Then:
  - The first directory that has any of them wins.
  - Two of them in one directory (`geo.clew` and `geo.sx`, or `geo.clew` and `geo/geo.clew`)
    refuse the import, naming both: a name means one file (LIB-Q17).
  - The match is exact in case, even on a file system that ignores case. So a document finds the
    same library on every platform, as `cvc_path_escapes` refuses the same paths everywhere
    (2.3).
  - The extension gives the dialect: `.clew` is clew, `.sx` is s-expressions, and `.ari` is a
    document's `functions:` (6.1).
  - A name found nowhere refuses the import, or skips it with `optional`. The message names the
    directories searched, as `cvc://`'s does, with the document's `library_path:` ones marked.
- **A path without its extension.** `import rings "shapes/rings"`, and
  `{uri: shapes/rings, as: rings}`, try the path as written and with `.clew`, `.sx` and `.ari`.
  Exactly one may exist, or the import refuses, naming them. This holds for files, `cvc://` and
  `cvcpkg://`, whose archive's file list is at hand. An `http(s)://` URI needs its extension,
  since each try would be a request. A merge entry's URI (no `as:`) is exact, as today.
- **What is recorded.** An instance's key is its canonical file, not the name that found it (6.5).
  So a snapshot, a coverage shard and an error name the file, and a restore does not search the
  path again (section 8).
- **Seen by the tools.** A static import by name is resolved at load, so the lint and the
  `requires:` scan see its library as they see a path's. `ari lib which geo` (LIB-9) prints the
  file a name finds and the ones it hides further down the path. `ari lib path` prints the path
  that its flags and environment give, with where each entry came from: a flag, the environment
  or a component directory.

### 6.4 Names

- An instance import binds `ALIAS.NAME` for each export. A dotted symbol is one symbol
  (STATE_EXEC_GRAMMAR.md, *Atoms*), as `string.length` is, so the reader and the printer need
  nothing, and the evaluator finds it as it finds any name.
- The names are bound in an import scope between the program's scope and the built-ins. A
  program's own `defun` or `<-` of the same name shadows the import, as a program shadows
  `string.length` today (developer guide §11). A document's own `functions:` entry with a name an
  import binds shadows it too, with a warning.
- An alias is a symbol without `.`. It may not be a prefix that one of the importer's natives
  already uses, so `import math` refuses, naming the module it would hide. That covers the standard
  library's modules and any prefix a host verb uses (`sim.step`, `http_cache.clear`, and V1's
  `volume.*` in #2212).
- Two imports that bind the same name refuse the load or the script, naming both. That happens
  for the same alias twice, or for `only:` names that meet. So `import geo` and `import cvc.geo`
  together refuse, and one of them takes another alias: `import cgeo cvc.geo`. The merge's "later
  wins" is not carried over.
- `(has? "geo.area")` answers whether the name is bound, as for any function. The `requires:`
  scan skips imported names, as it skips the document's `functions:` (§11.9).
- Errors and tracebacks name the library's file and line, the file the path found for a name,
  for example `geo.area (/home/me/harbor/lib/geo.clew:8)`.

### 6.5 Instances

- **The app's library table** holds each library instance under a key: the library's canonical
  URI, its text's sha256, and the grants it was made with. The table is a member of `cvc::app`, as
  `frozen_builtins` is.
- **The first import of a key** makes the instance:
  1. it reads the text and checks it (6.1);
  2. it makes the library's own imports, as instances too, recursively; a cycle refuses, naming
     the chain;
  3. it runs the top level once, under a budget of steps and memory, in a new scope whose outer
     scope is the library's gate (6.6);
  4. it freezes the scope.
- **Later imports with the same key share it**: every program of a document, every mount, and
  every process and exec group of the app. The scope is read-only, so threads share it as they
  share the standard library (docs/STATE_EXEC_THREADED.md 4.2).
- **Memory.** Nothing of an instance is charged to a process's heap, since frozen scopes are left
  out (`heap.cpp:42-50`). The table has caps of its own (6.10).
- **Reload.** A file library is watched as an import is today (§12.5). A changed file gives a new
  key, and a document that reloads gets new instances. A process that holds an old closure keeps
  the old instance until it lets go of it.
- **Two apps never share an instance.** LIB-1's multi-app test imports one library into two apps,
  with different grants, and shows that neither sees the other's.

### 6.6 What a library may be granted or denied

A library's authority is what its `requires` asks for, of what its import grants, of what the
calling program holds. The first two are fixed at import, the third at each call.

| Grant | What the library's functions may call |
|---|---|
| `core` (always held) | the core built-ins (§11.3), the standard library (§11.4), and the time verbs of §11.6 |
| `state.read` | the state verbs that read (§11.5 *Reading*), in the caller's scope |
| `state` | every state verb (§11.5: writing, atomic updates, watches, expiry), in the caller's scope |
| `messages` | §11.6 *Messages* and stdin, stdout and stderr, on the caller's channels, under its channel policy |
| `processes` | §11.6 *Processes*, *Waiting* and *Locks*: `spawn`, `fork`, `kill`, `snapshot`, `restore`, `pause`, `resume` and the lock forms |
| a grant token (§11.9) | the Ariadne verbs that token gates: `proc.run`, `net.origin` (with its origins), `access.settings`, ... |
| a family of §11.7 | the verbs under one of §11.7's headings that no token gates: `data`, `files`, `net`, `media`, ... (the names are fixed in LIB-3) |
| a verb's name | that verb alone, as a shell entry's `verbs:` grants one (`data-load`) |

- **The default.** An import without `grants:` grants what the library requires from `core`,
  `state.read`, `state` and `messages`. If the library requires anything else, the import refuses,
  naming it, and the importer must name it (LIB-Q3). Today's component libraries would name `data`
  in 11 files of 21 (2.8).
- `deny:` takes grants away, as it does for `load:`.
- A required grant that is not given refuses the import, naming it. An optional one is not held,
  and `has?` answers false for it in the library.
- **Bounded by the caller.** The gate never adds a verb. A library called from a sandboxed
  program, from a mount or from a relay client's program has at most that program's verbs. In a
  sandboxed importer, `grants:` can name only what the importer holds; anything more warns and is
  ignored, as for a mount's grants (§4.4).
- **How it is enforced.** A library's chain of scopes is: its top-level scope, then its imports'
  bindings, then its **gate**, then the app's frozen built-ins. The gate binds two kinds of native:
  - for each granted verb, a forwarder. At each call it finds the verb in the calling process's
    program scope and calls it there, so a state verb acts in the caller's scope and a message
    verb on the caller's channels;
  - for each known verb that is not granted, a native that raises, for example:

    ```
    PermissionError: geo.scan: proc-run: the library geo (lib/geo.clew) was not granted
    proc.run by its import (app.ari:12)
    ```

  A name that no verb has is a `NameError`, as today.
- **What crosses the boundary:**
  - A function the caller passes in (a callback, a native) runs with the authority it carries: a
    closure with its own scope's, a native as what it is. Passing `proc-run` to a library grants it
    on purpose, as a capability.
  - A closure the library returns is the library's, and keeps its gate.
  - `eval` runs in the scope it is written in (`stackless_evaluator.cpp:2865-2871`), so a
    library's `eval` stays behind its gate.
  - `spawn` of text gives the child the spawner's spawn context, not the library's. `spawn` is in
    `processes`, so a library without that grant cannot spawn.
- **Seen at load.** At import, each library function's calls are scanned as the `requires:` scan
  scans them (§11.9), against the library's grants. A call to a verb that is not granted warns at
  load, for example `geo.scan calls proc-run, which its import does not grant`. So most refusals
  show before anything runs.
- **Isolation, when it is wanted, is a mount.** A library with state of its own, or one that must
  hold authority its callers lack, is a module (`load:`), reached by messages (option D).

### 6.7 Importing at run time

- **When it runs.** An `import` that is not at the head of a script, and any `import` in a
  document's program, runs when it is reached. It is an async verb: the process waits while the
  library is read, checked and made into an instance, or not at all when the app's table has the
  key.
- **Where the names go.** It binds the names in the **process's top-level scope**, so they stay
  after the function that imported returns. Importing the same key again is a no-op. A later
  import of the same alias with another key refuses.
- **Who may.** It needs the new grant token `code.import` (§11.9).
  - The outermost local document and `cvc exec` hold it.
  - A mount holds it when its `requires:` asks for it and its slot grants it.
  - A sandboxed document's URIs are checked by `sandbox_uri_refusal` before a byte is read:
    `cvc://` and `cvcpkg://` pass, and files only as its sandbox allows.
  - Relay clients' programs and WASM guests never hold it.
- **The read lane** (predicates) cannot wait, so a run-time import there is an error. The names a
  static import bound are callable there, with the read lane's verbs.
- **What the checks see.** The lint and the `requires:` scan cannot see a run-time import's names.
  Calls to them are checked at run time, by the channel policy and the gate, as a name built at
  run time is today.

### 6.8 Versioned packages

- **A code package** is a cvcpkg package built `platform: any` and `build_type_independent: true`,
  as ariadne-components is. Its libraries install under `share/libcvc/ariadne/lib/ORG/NAME/`,
  whose `lib/` is on the library path by default (6.3). So an installed one is found by name:
  `import cvc.geo` finds `lib/cvc/geo/geo.clew`, and `import cvc.geo.rings` finds
  `lib/cvc/geo/rings.clew`. `cvc://lib/cvc/geo/geo.clew` still names it by path. The recipe's
  version is the package's version; a library's `meta.version` stays provenance only (§8.1).
- **Installed (P1): the way for a project.**
  1. A project lists its code packages in a cvcpkg requirements file, and installs them into a
     prefix of its own: `cvcpkg install --from cvc-requirements.yaml --prefix .deps`.
  2. The host is told the prefix: its `share/libcvc/ariadne/lib` by `--lib-path` or
     `CVC_ARIADNE_LIB_PATH`, or its `share/libcvc/ariadne` by `CVC_ARIADNE_PATH`, whose `lib/` is
     then on the path too (6.3).
  3. cvcpkg resolves the versions, writes its lockfile with each archive's sha256, and
     `cvcpkg verify` checks the prefix.
  4. An import may state `version: ">=1.2,<2"`. libcvc reads the lockfile of the prefix the
     library was found in (`<prefix>/share/libcvc-deps/lockfile.yaml`, up from the file), and
     refuses the import when the installed version is outside the range or the package is not in
     the lockfile. A library with a `version:` found outside any prefix refuses too.

  libcvc writes no lock of its own.
- **Fetched (P2): for documents that arrive without a prefix**, such as a shell entry, a browser
  build or a link.
  - The URI is `cvcpkg://ORG/NAME@VERSION/FILE` with an exact version (`2.1.0+cvc.1`). The variant
    is immutable, so the URI names its bytes.
  - `fetch_cvcpkg` checks the archive's sha256 against the registry's and caches it by hash, as for
    scene data. The file is served from the archive under `scene_package_file`'s path rules: no
    `..`, and no absolute path.
  - An import's `sha256:` pins the file against the registry itself.
  - A `cvcpkg://` code import with no version, or with a range, refuses. Code that runs with grants
    should not change under a document silently (LIB-Q9).
- **Integrity and authenticity.**
  - The archive's sha256 is the registry's, and the file's is the import's `sha256:` when given.
  - The variant's Ed25519 signature, when cvcpkg has one, is checked by LIB-8 against the
    publisher's keys, as `opening:`'s `refuse_unsigned` checks a document's (LIB-Q14).
- **One version per graph.** Within one document's import graph (its libraries, and theirs), a
  package has one version; two different versions refuse the load, naming both importers.
  Separate documents and mounts may use different versions, since instances are keyed by their
  text's hash and names are qualified per importer.
- **Publishing.** A library project has a recipe (LIB-7 gives a template), runs `ari lib check`
  and its tests in CI, and publishes as ariadne-components does (its `publish.yml`, with a
  publisher token).

### 6.9 A large project, laid out

```
harbor/
  cvc-requirements.yaml   its code packages, cvc/geo and cvc/units (cvcpkg)
  .deps/                  the prefix cvcpkg installs them into, with its lockfile
  app.ari                 the application: library_path [lib], imports boats and pipes
  tools/
    report.clew           a cvc exec script: import boats
  lib/
    boats.clew            library boats: imports cvc.geo by name, routes by path
    routes.clew           library routes
    pipes.clew            library pipes: relay and drain, channels as @ parameters
  tests/
    boats_test.ari        tests: library_path [../lib], imports boats (ari test)
```

Run from `harbor/`, with the prefix on the path once:

```sh
export CVC_ARIADNE_LIB_PATH="$PWD/.deps/share/libcvc/ariadne/lib"
ari app.ari                                  # lib/ comes from app.ari's library_path:
cvc exec --lib-path lib -f tools/report.clew  # a script names its directory with the flag
```

`app.ari`:

```yaml
dsl: clew
library_path: [lib]
import:
  - {lib: boats, grants: [state]}
  - {lib: pipes, grants: [messages]}
channels: [boats.in, boats.out]
init: |
  pipes.relay @boats.in @boats.out boats.parse-line
```

`lib/boats.clew`:

```clew
library boats
  export parse-line fleet-size
  requires state

import cvc.geo
  version ">=1.2,<2"
import routes "routes"

defun parse-line (line)
  string.split (string.trim line) ","

defun fleet-size (@fleet)
  length (state-child-names fleet)
```

- `boats.parse-line` is passed to `pipes.relay` as a value: a closure, which runs with the
  `boats` library's gate when `relay` calls it.
- The lint follows `@boats.in` and `@boats.out` into `pipes.relay`'s summary, and checks them
  against `channels:`.
- `import cvc.geo` finds the installed package's `geo.clew` through `CVC_ARIADNE_LIB_PATH`, and
  binds `geo`. `import routes "routes"` finds `lib/routes.clew` beside `boats.clew`, whatever the
  path holds, so `boats` keeps its sibling if it is installed elsewhere.

### 6.10 Limits

- A library's text: at most 16 MiB, the `file` scheme's cap.
- A library's top level: a budget of steps and the allocation limit.
- Imports: 32 deep and 4096 libraries per graph, as today.
- The app's table: a cap on instances, with unreferenced instances dropped first.

LIB-1 fixes the two new values.

## 7. The channel lint and `@path` parameters

- **Each library is summarised once.** When an instance is made, `static_channel_refs`' fixed
  point (#2202) runs over the library's own functions. For each export it records which of its `@`
  parameters reach a `msg-*` verb (directly, or through another of the library's functions or
  imports), and the literal channels its body uses. The summary is kept with the instance.
- **The importer's lint looks the summaries up by the names it sees.** The defun table that the
  lint follows holds the importer's own functions and, for each instance import, each export under
  `ALIAS.NAME` (and the bare name, for `only:`), with its summary. So this program lints `p.in` and
  `p.up` against the importer's `channels:`, as a local `relay` does after #2202:

  ```clew
  import pipes "lib/pipes.clew"
    grants messages
  pipes.relay @p.in @p.up string.upper
  ```

  Under `strict`, an undeclared `p.up` refuses the load.
- **A library's literal channels** are its importer's channels at run time: a library's
  `msg-send "jobs"` sends on the caller's `jobs`.
  - So each importer must declare them, as today. The lint says, for example,
    `channel 'jobs' (used by geo.scan, lib/geo.clew:14) is not declared`.
  - `ari lib check` warns about a literal channel in a library, and the guide says to take channels
    as `@` parameters.
  - Two libraries that use the same literal channel would share it in the caller's scope. The lint
    names both when it sees that (LIB-Q13).
- **`@path` at the call.** The mark belongs to the closure (`closure::path_params`), so
  `geo.ring-area @tank` passes the path `"tank"`, whether the closure is reached as
  `geo.ring-area` or as a bare `only:` name.
  - Through `apply`, `map` or a variable the mark is lost, as for any function
    (at-paths-validation.md).
  - The path resolves under the caller's root, so the library reads the caller's `tank` (it needs
    `state.read`).
- **Merged imports** are linted as today, since their text is in the document's functions.
- **The isolation check.** #2202 moves the Runtime's isolation check onto the same reader, and
  it takes the same summaries (unverified: from the PR's description).
- **What this waits for.** LIB-4 needs #2202 merged, with its fix for the first-form bug, since
  imports add programs where that bug bites. LIB-2's static imports read every form at a script's
  head, not only the first.

## 8. Snapshots, migration and `spawn`

- **What a snapshot writes.** Each library instance that a process reaches (through a closure
  whose chain of scopes ends in one) is written once, in a table of the snapshot's libraries:
  - its canonical URI and its text's sha256;
  - its text;
  - its grants and the names it binds.

  Closures point into that table by index, and the instance's scopes are not written as values.
  Without this rule, the codec would treat the instance's frozen scope as it treats the
  built-ins' (`state_value_codec.cpp:1559`), which hold natives only (read, not run). A library's
  closures need a rule of their own.
- **Restore.** For each library in the snapshot:
  1. The restorer's app checks the text against its hash; the snapshot's checksum and seal cover
     the text too.
  2. It looks up the key, with the grants the restore allows. An identical instance is shared;
     otherwise one is made from the snapshot's text.
  3. The grants are the lower of the snapshot's and what the restorer's program holds, as
     `restore_env::admit` does for limits.
  4. A library the restorer may not import (no `code.import`, or the sandbox's URI rules refuse
     it) refuses the restore, with reason `"library"`, naming the library. Nothing starts.
- **Why the text, and not only the hash.** A snapshot that moves to another app may land where the
  library is not installed: the ari-to-ari move, a shell's move into a sandbox process, or
  `set_snapshot_key` between runs. The text makes the snapshot self-contained, and the hash lets an
  app that has the library share it rather than copy it. The shipped component libraries are at
  most 15 KB of text each (2.8).
- **`spawn` of a function (#2199)** uses the same codec, so the child shares the parent's instance
  (same app, same key). Its `"authority"` refusal for isolated children looks at natives held as
  values. A library's gate is not a value the function holds, so an isolated child may call
  library functions, under its own authority, since the gate forwards to the child's verbs.
- **Run-time imports** are bindings in the process's top-level scope, so they are written as any
  binding to a library closure is.
- **Names are not looked up again.** A snapshot holds each library by its canonical file and
  hash, not by the name that found it. A restorer whose library path differs gets the same
  library, and a change to `sys.ariadne.libraries.path` never changes a restored process's code.
  The library path itself is the app's setting, not the process's, so a snapshot does not carry
  it.
- **Families** (MC.6-MC.8): one table of libraries per family snapshot, shared by its members.
- **Migration between nodes** (the coordinator's `migrate`) moves metadata only, no evaluator
  state, so nothing changes there.
- **`@path` marks** survive, since `__path_params__` belongs to the closure and is written with it
  (#2202).

## 9. `ari fmt`, `.clew` printing and coverage

- **The new forms read and print as any form.** `import geo` is `(import geo)`,
  `import r cvc.routes` is `(import r cvc.routes)`, and `import rings "shapes/rings"` is
  `(import rings "shapes/rings")`. Its clauses are the lines under it (`only relay` is
  `(only relay)`), and `library` and its clauses read the same way. The clew reader, the printer,
  `convert_source`, `cvc exec --print` and `unparse` need nothing new. LIB-2's documentation pairs
  both spellings for `state_exec_corpus_test`:

  ```lisp
  (import pipes (only relay) (grants messages))
  ```

  The printer writes it on one line when it fits the width, and over several lines when it does
  not, by its rule for any call (STATE_EXEC_GRAMMAR.md, *Printing*; the exact break is
  unverified).
- **Qualified names** are symbols, and print as they are written.
- **`ari fmt`** writes a document's program texts again. It leaves the `import:` block, which is
  data, as written; LIB-1 adds the new keys (`lib:` and `library_path:` among them) to the
  schema. `ari fmt --to clew` on a document does
  not touch its libraries: each file keeps its own dialect (§8.1, `dsl:`). A clew library imports
  into an s-expression document, and the other way round.
- **Library files.** LIB-9 lets `ari fmt` take `.clew` and `.sx` files too. It writes them again,
  or converts them with `--to`, in place, with `--check`, as `cvc exec --print` does. Today that
  is `cvc exec --print clew -f lib.sx > lib.clew`, by hand.
- **Exports** are names, so a conversion keeps them. `ari lib check` (LIB-9) lists them.
- **Coverage.** A library's functions count where they are written: ACV-4 already covers an
  imported library's functions. An instance's top level runs once per app, so it counts once. A
  file fetched from a package is keyed by its `cvcpkg://` URI and version, not by its cache path,
  so shards from several machines add up.

## 10. Compatibility

- An `import:` entry with neither `lib:` nor `as:` keeps today's meaning: a bare URI or
  `{uri, optional}` is merged into the one namespace (the later wins, with a warning) and runs as
  the prelude, with its importer's full authority. Its URI is exact, with no extension found. The
  23 importing components are unchanged.
- A bare string entry is still a URI. `import: [geo]` is the file `geo` beside the document, as
  today, not the library `geo`, which is why a document names a library with `lib:`.
- The new keys (`lib`, `as`, `only`, `rename`, `grants`, `deny`, `version` and `sha256`, and the
  document's `library_path:`) need a reader that has them. A document that uses them sets
  `meta.min_libcvc` to the first release that has them, as a document that uses `capacity:` does.
- An older reader warns about an `.ari` library's `exports:` and merges the library as today.
- Moving a component to `as:` changes its callers' names (`table-int` becomes `table.int`, say).
  LIB-9 does it file by file, in reviewed PRs. It starts with the duplicated helpers of 2.8, as one
  shared library; the old names can stay as one-line `defun`s for a release.
- The library path is new, so it changes no existing import, and `CVC_ARIADNE_PATH` and
  `--component-path` keep their meaning for `cvc://`. Their `lib/` directories join the library
  path, which only an import by name reads.
- `cvc exec` scripts without `import` are unchanged. `import` was a `NameError` before, so no
  script used it. `(has? "import")` lets a program tell whether its host has the form.

## 11. Security

- **LIB-S1. A library is code its caller runs.** Confinement limits what a library can do, not
  what it computes. A library with `state` can write anything in its caller's scope, and one with
  `messages` can send on any channel its caller may. The guide says so, and `ari lib check` lists
  the verbs each export calls.
- **LIB-S2. The confused deputy.** A library can ask a more privileged process, by message, to act
  for it. Grants do not stop that; the receiver's checks do, as between documents today.
- **LIB-S3. The ways out of the gate.** 6.6 covers `eval` (lexical) and `spawn` of text (a
  `processes` grant). LIB-3's tests try each way out: `eval`, `apply`, `spawn`, `send` to a class
  method, a restored closure, a `defclass` method, and a watch handler a library installs (which
  runs behind the library's gate).
- **LIB-S4. The supply chain.** A run-time `cvcpkg://` import names an exact, immutable variant,
  checked by the registry's sha256, and `sha256:` pins it against the registry. Signatures are
  LIB-Q14. A yanked variant stops resolving (cvcpkg's rule), so a document pinned to it fails
  loudly rather than running something else.
- **LIB-S5. Sandboxed importers.** A sandboxed document's imports are checked by
  `sandbox_uri_refusal` before a byte is read (`resolve_for`, `loader.cpp:612`), and their grants
  are bounded by the document's. Its run-time imports need `code.import`. Its imports by name
  search the app's path, whose directories the host chose, and it may read their files as it may
  read `cvc://` ones. Its own `library_path:` stays inside its directory.
- **LIB-S6. Denial of service.** A library's top level runs under a budget, and instances count
  toward the app's caps. A run-time import waits as any async call does, and counts against its
  process's time.
- **LIB-S7. Snapshots.** A restore never raises a library's grants above the restorer's, and
  checks the text against its hash before making an instance of it.
- **LIB-S8. The library path.** Whoever can write `sys.ariadne.libraries.path`, or put a file in
  one of its directories, chooses the code behind every import by name. So the path is the
  host's:
  - no document can write it (§7.3);
  - a host that lets clients write its state tree refuses their writes under
    `sys.ariadne.libraries`, and LIB-1 checks each host that does;
  - the working directory is never on it, and later relative entries are skipped (LIB-Q19);
  - a document's `library_path:` changes its own graph only;
  - `ari lib which` shows what a name finds and what it hides.

  A library's grants do not depend on which directory it came from: a library found by name gets
  what its import grants, as one found by path does.

## 12. Questions for Joe

| # | Question | Options | Recommendation |
|---|---|---|---|
| **LIB-Q1** | The shape | (a) instances with qualified names, run in the caller's process (B); (b) the merge with prefixes (A); (c) modules as values (C); (d) libraries as services (D) | **(a)**: namespaces and confinement on the standard library's frozen scopes, at a normal call's cost. (c) can follow over (a); (d) is `load:` already (5.1) |
| **LIB-Q2** | How a qualified name is written | (a) `geo.area`, the standard library's form; (b) `geo:area` (Racket's `prefix-in`, Guile's `#:prefix`); (c) `geo/area` (Clojure) | **(a)**: one spelling for C++ modules and DSL libraries, and no reader change (6.4) |
| **LIB-Q3** | What an import grants when it says nothing | (a) what the library requires of `core`, `state.read`, `state` and `messages`, anything else named; (b) `core` only; (c) everything the importer holds, as today | **(a)**: covers the component libraries' common case, and names every host verb beyond it (6.6) |
| **LIB-Q4** | `import:` without `as:` | (a) kept as it is, with components converted in reviewed PRs; (b) kept, with a lint warning under a setting; (c) every import made an instance, with `only: "*"` for compatibility | **(a)**: (c) changes what a library function sees, since today it may call its importer's functions (section 10) |
| **LIB-Q5** | What a library exports without `export` | (a) every top-level name; (b) nothing; (c) every name not starting with `_` | **(a)**: as a document's `functions:` is today; `export` narrows it |
| **LIB-Q6** | A library's top level | (a) definitions only, then frozen; (b) any code, run once at the first import (Python) | **(a)**: an instance can then be shared, frozen, across programs and threads (6.1) |
| **LIB-Q7** | Imports in a script | (a) `import` forms, static at the head and run-time elsewhere; (b) a header block of its own; (c) also a `cvc exec --import alias=uri` flag | **(a)**, with (c) later if asked |
| **LIB-Q8** | Who owns packages | (a) cvcpkg owns versions, the lock and integrity: installed packages first, run-time `cvcpkg://` second; (b) a lock file of libcvc's own (`cvc.lock`) for both; (c) vendoring only | **(a)**: cvcpkg already pins, locks, verifies and yanks (2.9) |
| **LIB-Q9** | Versions in a run-time `cvcpkg://` import | (a) exact only; (b) ranges too, resolved at load against the registry's list, newest match; (c) no version: the newest, as for scene data | **(a)**: an exact variant is immutable, so the URI is its own lock (6.8) |
| **LIB-Q10** | Two versions of one package in one document's graph | (a) refused; (b) allowed (Node) | **(a)**: one version per graph; separate documents and mounts may differ |
| **LIB-Q11** | Libraries in snapshots | (a) the text once, by hash, shared or rebuilt under the restorer; (b) by reference only; (c) the closures copied, as today | **(a)**: self-contained moves, and shared instances where the library is already there (section 8) |
| **LIB-Q12** | Who may import at run time | (a) the holders of a `code.import` grant token; (b) nobody in a sandboxed document | **(a)** (6.7) |
| **LIB-Q13** | Literal channels in a library | (a) allowed, each importer declares them, and `ari lib check` warns; (b) refused; (c) a library's `channels:` declared for its importers | **(a)**: the guide steers to `@` parameters; (c) would let two libraries share a channel silently (section 7) |
| **LIB-Q14** | Signed packages | (a) a sandboxed importer's slot's `refuse_unsigned` applies to its imports' packages too; (b) every run-time `cvcpkg://` code import must be signed; (c) the registry's sha256 only | **(a)**: the rule a document already has, applied to the code it brings in |
| **LIB-Q15** | Cycles among instance imports | (a) refused, naming the chain (Racket); (b) allowed, with names bound late | **(a)**: an instance must be complete before it is frozen |
| **LIB-Q16** | Where this is tracked | (a) state-exec-lang, where this design is recorded; (b) the same, with LIB-7's and LIB-8's cvcpkg parts also in the cvcpkg workstream | **(b)** |
| **LIB-Q17** | A name, or a path without its extension, that more than one file could answer | (a) the path as written and with `.clew`, `.sx` and `.ari`: within one directory exactly one may exist, or the import refuses, and the first directory of the path that has one wins; (b) a fixed order, `.clew` first, the first found wins; (c) `.clew` only | **(a)**: a name then means one file, and a second dialect's copy beside it is an error, not a silent choice (6.3) |
| **LIB-Q18** | Which file a directory's name finds | (a) `cvc/geo/geo.clew`, named as its directory is; (b) `cvc/geo/main.clew` (Racket's `main.rkt`; Python's `__init__.py` and Node's `index.js` are the same idea); (c) no directory form: `cvc.geo` is `cvc/geo.clew` only | **(a)**: a package's libraries stay in its own directory (6.8), and every file is named for its library |
| **LIB-Q19** | What adds directories to the path besides flags, the environment and the state tree | (a) a document's `library_path:`, relative to it and searched first for its own import graph, and never the working directory; (b) the working directory's `lib/`, last, as `cvc://` searches `.` last; (c) the outermost document's or script's own directory, first (Python's script directory) | **Decided 2027-01-01: (a).** Joe: "use the document library_path key, not the working directory". He kept two uses of the working directory that are not searches: a relative `--lib-path` or `CVC_ARIADNE_LIB_PATH` entry made absolute at start (6.3), and a relative path in text with no file (6.2). A project names its directories once, in the document, and no import changes with the directory a host starts in; Python added `-P` to undo (c) (6.3) |

## 13. Phases

Sizes are engineer-days, for ordering and comparing, as in ARIADNE_STDIO.md section 9.

| Phase | Content | Needs | Size |
|---|---|---|---|
| **LIB-0** | This document | — | 1 |
| **LIB-1** | Instances in documents. The app's library table on `cvc::app`; the definitions-only check; making an instance and freezing it; `.clew` and `.sx` library files; `import:`'s `lib:`, `as:`, `only:`, `rename:` and `optional:`; the import scope and qualified bindings in every program's scope; the alias and clash rules; cycles refused. The library path: `sys.ariadne.libraries.path`, filled from `--lib-path`, `CVC_ARIADNE_LIB_PATH` and the component directories' `lib/`, read at each lookup; a document's `library_path:`; extensions found; the exact-case match; the refusal of writes from clients. The schema, ARIADNE_SPEC.md §2.3, §4.4 and §8.2, the guide. Loader and runtime tests, a multi-app test with two paths, a test that changes the path live, and TSan on shared instances | LIB-Q1, Q2, Q5, Q6, Q15, Q17, Q18 (Q19 is decided) | 8-12 |
| **LIB-2** | Scripts. Static `import` forms at the head of a `cvc exec` script, by name and by path; `cvc exec --lib-path`; paths relative to the script's file; `cvc exec`'s errors and exit status; pycvc's `Exec.run` with a base directory and a `lib_path`. CLEW.md's and the corpus's paired examples | LIB-1; LIB-Q7 | 3-5 |
| **LIB-3** | Grants. A library's `requires`; an import's `grants:` and `deny:`; the gate, with its forwarders and refusals; `has?` in a library; the load-time scan of library calls; the §11.7 family names; the escape tests of LIB-S3; a sandboxed importer | LIB-1; LIB-Q3 | 6-9 |
| **LIB-4** | The lint. Library summaries; qualified names in `static_channel_refs`' table; literal channels named with their library; the `requires:` scan skipping imported names; the isolation check | #2202 merged; LIB-1 | 3-4 |
| **LIB-5** | Snapshots. The codec's table of libraries by hash; restore sharing or rebuilding an instance under the restorer; the `"library"` refusal; family snapshots; `spawn` of a function; the ari-to-ari move; both schedulers | LIB-3; #2199 merged; LIB-Q11 | 5-7 |
| **LIB-6** | Run-time import. The async `import` verb; binding in the process's top-level scope; the `code.import` token; the sandbox's URI rules; the read lane's refusal; reload | LIB-3; LIB-Q12 | 4-6 |
| **LIB-7** | Installed packages. A recipe template for code packages; `share/libcvc/ariadne/lib/`, found by name (`cvc.geo`) and as `cvc://lib/`; finding the prefix a library was found in; reading its lockfile for `version:`; cvcpkg's documentation; a first library published | LIB-1; LIB-Q8 | 4-6 |
| **LIB-8** | Run-time `cvcpkg://` import. A `cvcpkg` URI handler for code, blocking and async, over `fetch_cvcpkg` and the package's files; exact versions only; the `sha256:` pin; signatures; the browser build | LIB-6, LIB-7; LIB-Q9, Q14 | 5-8 |
| **LIB-9** | Tools and the first users. `ari fmt` on `.clew` and `.sx` files; `ari lib check` (exports, the definitions-only check, literal channels, the verbs each export calls); `ari lib which` and `ari lib path`; the duplicated component helpers moved into one shared library | LIB-3, LIB-4 | 5-7 |

- **Total for LIB-1 to LIB-9:** 43-64 engineer-days. The library path adds 3-4 of them, to LIB-1
  and LIB-9.
- **The shortest useful path** is LIB-1 to LIB-4, 20-30: namespaced, confined libraries of local
  files, found by name or by path, in documents and scripts, seen by the lint. LIB-7 can follow
  LIB-1 directly.
- **Work in flight this must not collide with:**
  - #2202 (`@name` parameters) edits the evaluators, `static_channel_refs` and the lint. LIB-4
    comes after it.
  - #2199 (`spawn` of a function) and #2200 (`argv` and `parse-args`) edit `intrinsics.cpp` and
    `cvc exec`. LIB-2 and LIB-5 come after them.
  - The clew conversion of the 111 component files (the state-exec-lang plan) rewrites the same
    `functions:` blocks that LIB-9 moves. The two are ordered when LIB-9 starts.
  - ariadne-coverage: the new verb and form need coverage entries, stubs in
    `cvc://testing/stubs.ari`, and document tests.

## 14. Unverified

- **The probes** ran on a build of a canvas branch (f3d9abcee) on master 8872362c4, not of
  c4570a6f3. `loader.cpp`, `uri.cpp`, `src/cvc-cli/main.cpp` and `src/cvc/state/state_exec/` are
  unchanged between those two masters. The branch's one change to imports is a warning about an
  `arena:` block after the merge.
- **The prelude's parse**: that nothing caches it was found by searching for a cache by name. It
  was not measured.
- **The codec and frozen scopes**: how `state_value_codec.cpp` writes a frozen scope that holds
  closures was read, not run.
- **Threads**: that a closure's caches (`body_expr`) are set before its scope is frozen, so that
  exec groups on several threads can call one library function at once. LIB-1 checks it under
  TSan.
- **The gate's forwarders**: that a native can find the calling process's program scope at each
  call, on both schedulers and in exec groups. `cvc exec`'s intrinsics reach the running process
  through `current_process()` (`main.cpp:3460`), which suggests it can.
- **#2202 and #2199**: what section 2.6, 2.7, 7 and 8 say of them comes from their descriptions
  and the workstream's notes, not their code.
- **`fetch_cvcpkg` in the browser build**, and whether the registry's `version=` query matches
  `2.1.0` to `2.1.0+cvc.1`.
- **cvcpkg**: whether a requirements file entry takes a range, and whether `cvcpkg verify` hashes
  each installed file or only the archives.
- **The printer's line break** for an `import` with clauses.
- **Who can write `sys.ariadne.libraries.path`:** that a `cvc exec` program's scope is the
  application's root was not checked, and neither was which hosts let clients write their state
  tree (arisrv's relays, the state server). Section 7.3 of the spec, that a document's programs
  cannot name `/`, was read, not run.
- **Matching case on a file system that ignores it** needs the directory's own entry names, not
  `is_regular_file` as `cvc://` uses. How costly that is on a large directory was not measured.
- **The survey of component verbs** (2.8) is a regular expression over the `functions:` blocks,
  not a parse.
- **The prior-art table** is from the projects' documentation. Node's policy removal and
  permission model, Guile's `(ice-9 sandbox)`, Racket's sandbox, PEP 751 and LavaMoat were checked
  on the web (section 15). The rest was not re-checked, the *Search path* and *Extension* rows
  among it: Python's `-P` and `PYTHONSAFEPATH`, Node's `NODE_PATH` and extension order, Racket's
  collections, `-S` and `main.rkt`, and Guile's `-L` and `%load-extensions`.

## 15. How this was made

- **Tracker first.** `ws which` listed several workstreams (ariadne-scripting, ariadne-stdio,
  cvcpkg and others). The item was recorded in state-exec-lang, as asked, in
  transfix/workstreams#9025. state-exec-lang's TODO.md and `at-paths-validation.md` were read, and
  so were the shared notes on #2199 and the terminal-sessions design.
- **Documents read:**
  - ARIADNE_SPEC.md §2.3, §4.1, §4.4, §7.2-§7.4, §8.1-§8.2, §11.1, §11.3 (*Code*), §11.7's opening
    and §11.8-§11.9;
  - STATE_EXEC_DEVELOPER_GUIDE.md §9 and §11;
  - CLEW.md's opening, *State and places* and *Converting a file*, and STATE_EXEC_GRAMMAR.md's
    *Atoms*;
  - ARIADNE_TERMINAL_SESSIONS.md (#2211), for the form of this document.
- **Code read** in a checkout of master c4570a6f3, with the editor's read and search tools:
  - `loader.cpp` (imports, functions, grants, the channel lint), `uri.cpp`, `sandbox.cpp`,
    `data.cpp`, `scene_geometry.cpp`, `app_runtime.cpp`, `sandbox_programs.cpp` and `fmt.cpp`;
  - `inc/cvc/ariadne/widget.h`, `inc/cvc/state/state_exec/builtins.h` and `types.h`;
  - `heap.cpp`, `state_value_codec.cpp` and `stackless_evaluator.cpp` (`eval`);
  - `src/cvc-cli/main.cpp` (`cmd_exec`).
- **The component survey** (2.8) counted files and `defun`s with `grep`, and classified their
  `functions:` blocks with a short Python script.
- **PRs:** #2202's description, read with `gh pr view`. #2199 from the shared notes on it.
- **cvcpkg**, a checkout at e38bca7f: `docs/release-channels.md`,
  `docs/getting-started-tutorial.md`, `docs/api-reference.md`, `src/cvcpkg/lockfile.py` and
  `cvc-requirements.yaml`. **ariadne-components**: its README, its recipe and
  `docs/development.md`.
- **Two probes**, with `ari` and `cvc` from the build described in section 14, run on files in a
  scratch directory:
  1. `ari check` on a document with `import: [cvcpkg://cvc/geo@1.0.0/geo.ari]`: the warning quoted
     in 2.3, exit 0;
  2. `cvc exec -f use.clew`, where `use.clew` starts `import geo "geo.clew"`:
     `NameError: unknown function or special form: import`.
- **Web, 2026-12-31:**
  - [Node's permission model](https://nodejs.org/api/permissions.html), and the
    [commit that removed `--experimental-policy`](https://github.com/nodejs/node/commit/6bc4bfe);
  - [Guile's sandboxed evaluation](https://www.gnu.org/software/guile/manual/html_node/Sandboxed-Evaluation.html);
  - [Racket's sandboxed evaluation](https://docs.racket-lang.org/reference/Sandboxed_Evaluation.html);
  - [PEP 751](https://peps.python.org/pep-0751/) and the
    [`pylock.toml` specification](https://packaging.python.org/specifications/pylock-toml/);
  - [LavaMoat's policies](https://lavamoat.github.io/guides/policy).
- **The revision after Joe's review** (2027-01-01) read, at the same master:
  - `cvc_uri_search_dirs`, `register_cvc_uri_handler`, `cvc_path_escapes` and `split_env_list`
    in `uri.cpp`, and `sync_resolver_caps_from_state` in `uri_state.cpp`;
  - `--component-path` in `host_cli.cpp`, and its callers in `src/ari/main.cpp`,
    `src/arigl/main.cpp`, `src/arisrv/main.cpp` and `app_runtime.cpp`;
  - `registry_url` in `data.cpp`;
  - ARIADNE_SPEC.md §7.1-§7.3 (scopes and confinement) and §11.5's `state-set-tree`.
- **Nothing was built.**

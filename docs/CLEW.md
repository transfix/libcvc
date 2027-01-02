# Clew: the state_exec DSL without the parentheses

Clew is a second way to write the state_exec DSL. It is the same language with the same forms,
values and evaluator. Indentation shows the nesting that parentheses show in the classic text.
A clew text reads into the same s-expressions, so a program runs, steps, snapshots and reports
coverage exactly as its classic spelling does.

```lisp
(defun total (rows)
  (<- sum 0)
  (for r rows
    (<- sum (+ sum (get-attr r "n"))))
  sum)
```

```clew printed
defun total (rows)
  sum <- 0
  for r rows
    sum <- sum + (get-attr r "n")
  sum
```

> **Status (T1-4b).** The clew reader and the printer are built, and clew runs: a `.clew` script
> file, `cvc exec --dialect clew`, `(parse text "clew")`, pycvc's `Exec.run(src,
> dialect="clew")`, and an `.ari` document's `dsl: clew` and `!clew` fields. Every `clew` block in
> this guide is paired with the `lisp` block before it, and `state_exec_corpus_test` checks that
> the two read as the same forms. A block marked `clew printed` is also exactly what the printer
> writes for its `lisp` block. `@path` (T1-6), and indexing, groups, `@a.{i}` segments and
> `0x`/`0o`/`0b` numbers (S1), are in the classic reader, so clew has them too. Operators are
> infix on a clew line and in `[ ]` and `{ }` (S2, rule 7). The exact rules, errors and positions are
> in [STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#clew). The design and its evidence are in the
> state-exec-lang workstream's `SCOPING.md` §2.2.

Contents:

- [Which text is clew](#which-text-is-clew)
- [The seven rules](#the-seven-rules)
- [Errors](#errors)
- [State and places](#state-and-places)
- [Indexing, groups, numbers and bits](#indexing-groups-numbers-and-bits)
- [Operators](#operators)
- [Scope: `<-` and `<<-`](#scope---and--)
- [Surprises](#surprises)
- [Converting a file](#converting-a-file)

## Which text is clew

Clew is opt-in, and nothing guesses. Classic text stays classic. What reads clew:

- **A `.clew` script file.** `cvc exec -f job.clew` runs it, and `cvc coverage report` models it
  as clew in a code base. `--dialect clew` reads any script as clew (`-e` too), and
  `--dialect sexp` reads a `.clew` file as s-expressions.
- **`(parse text "clew")`** in a program: the text's forms, as `(parse text)` gives a classic
  text's. `(eval (parse text "clew"))` runs it.
- **pycvc's `Exec.run(src, dialect="clew")`.** A dialect that isn't `"sexp"` or `"clew"` raises
  `ValueError`, and runs nothing.
- **The exec console** (`components/dev/exec_console.ari`) with `clew` picked in its dialect box:
  each entry after the pick is read as clew. The box is `ID.dialect` in state.
- **In C++,** `parse_options::dialect = text_dialect::clew` for `parse()`, `parse_all()` and
  `script_reader`, and `execute_options::dialect` for a scheduler's `execute`, either scheduler.

```
$ cvc exec -f total.clew
6
$ cvc exec --dialect clew -e "+ 1 2 3"
6
```

A process reads its script the same way whatever it is written in: at submit, or a slice at a
time inside the process (`parser.step_tokens`). A syntax error is a parse error with its line and
column either way. Coverage keys a clew script's lists where its lines are written: a list made
from a line at the line's first item.

### In an `.ari` document

- **`dsl: clew`** at the top of a document makes its programs clew: its program blocks
  (`functions:`, `init:`, `on_tick:`, `on_key:`, `on_pointer:`, `on_signal:`, and each test of
  `tests:`), the code inside its tests (the `run:` of a test written as a map, and a scripted
  test's `run:` steps and `wait:` expressions), and the handlers and predicates of its widgets,
  menus, key bindings and scene nodes (`on:`, `on_click:`, `on_change:`, `on_select:`,
  `on_pick:`, the other `on_*` fields that hold a program, and `visible_when:`, `enabled_when:`
  and `disabled_when:`). `dsl: sexp` is the default. Any other value refuses the load.
- **The YAML tag `!clew`** makes one text clew, in any document and in any field:
  `functions: !clew |`, or `on: !clew state-set "go" 1`. On a map or a list it warns and does
  nothing.

```yaml
meta: { name: Counter }
dsl: clew
functions: |
  defun bump (n)
    @count <- + n 1
init: |
  @count <- 0
root:
  - button: Add
    on: bump @count
  - text: ""
    bind: (str @count)
tests:
  adds_one:
    - click: {text: Add}
    - wait: '@count == 1'
    - run: assert {@count == 1} "a click adds one"
```

A scripted test's steps are input, so only their code is clew: a `run:` step's program, and a
`wait:` step's expression, `wait: EXPR` or `wait: {until: EXPR}`. Its keys, typed text and
targets are what they say, so `type: (hi)` types `(hi)`, and a `wait:` that is a whole number
counts frames. A failed `wait:` is named in the report as it is written, in clew.

A handler is looked for under the blocks that hold widgets, menus, keys and scenes (`root:`,
`windows:`, `menubar:`, `keys:`, `scene:`, `units:` and the like). A data block such as `state:`
or `data:` is read as written, whatever its keys. A widget's other fields, such as `text:`,
`bind:` or `color:`, take a state key or an expression in parentheses, which reads the same in
either dialect, so they stay as written. A one-line handler is one line of clew: `on: bump @count`
is `(bump @count)`, and a bare name a host handles (`on: quit`) is that name in either. Two forms
on one line are one call in clew, so `(a) (b)` is `((a) (b))`: write them as two lines of a
literal block. Each file says for itself: an `import:`ed library or a `load:` fragment is read by
its own `dsl:` and tags, not by the document's.

The loader reads each clew field as the s-expressions it reads into, before anything else reads
the document. So every host runs it as it runs any other program, the schema check and
`ari validate` see it, and coverage keys its lists where its lines are written. A clew error
refuses the load, at its line and column in the file. In an import it warns and the library isn't
imported, and in a `load:` fragment it warns and the fragment isn't mounted.

Write a clew field of more than one line as a literal block (`|`). A folded block (`>`) or a
plain text over several lines joins its lines into one, and clew's lines are its structure. YAML
reserves `@` at the start of a plain text, so a handler that starts with a path is quoted
(`visible_when: '@ui.flag'`) or written `ref "ui.flag"`, after a tag too (`!clew '@ui.flag'`). So
is one that starts with `{` or `[`, or holds `: `; `ari fmt` quotes them when it writes clew. In
either dialect, a `#` after a space starts a YAML comment in a plain text: `on: (f "a" #t)` loads
as `(f "a"`. Write `true` and `false`, or quote the text.

`ari fmt --to clew doc.ari` converts a document's programs to clew, and `--to sexp` converts
them back ([Converting a file](#converting-a-file)).

## The seven rules

1. **Inside parentheses, nothing changes.** Newlines and indentation mean nothing there. Quotes,
   strings, raw strings, bytes and comments are as in the classic text
   ([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md)).
2. **A line is a form.** Outside parentheses, the first token on a physical line starts a
   logical line. A parenthesized datum that runs over several lines continues its line, so what
   follows its `)` belongs to the same line.
3. **A line's value.** A line with one item and no block under it is that item: `x` is `x` and
   `(f)` is `(f)`. Any other line is a list of its items, followed by one element for each line
   of its block.
4. **A block** is the lines under a line, indented deeper, all at one column. Blank lines and
   comment lines don't count. A tab in indentation is an error, and so is a line that dedents to
   a column no open block uses. Top-level lines may start at any column.
5. **Assignment.** When a line's second item is `<-` or `<<-`, the line is
   `(<- first REST)` or `(<<- first REST)`, where `REST` is the rest of the line and its block,
   read as a line of its own. Inside parentheses there is no infix: `(x <- y)` is a list of three
   symbols.
6. **`\` groups.** A line holding only `\` is a list of its block's lines, with no head. It is
   for a list of lists written one per line, such as a long `let` binding list.
7. **Operators are infix.** C's operators between values make calls, with Rust's precedence: a
   line whose second item is an operator is one expression, `a + b * c`, and an operator further
   on makes the rest of the line the head's only argument, `print x + 1`. A line that starts with
   an operator is a prefix call, as before: `+ n 1`. Inside parentheses every call is prefix:
   `(+ a b)`. [Operators](#operators) has the table.

Rule 3, a call with a block. Each line under `defun` is one element, and a line with more than
one item is a call:

```lisp
(defun clamp (n)
  (print "clamping" n)
  (if (> n 10) 10 n))
```

```clew printed
defun clamp (n)
  print "clamping" n
  if {n > 10} 10 n
```

Rule 5 takes the rest of the line as the value, so a value can be a call without parentheses,
and a value with a block spans its lines:

```lisp
(<- n (+ n 1))
(<- label (if (> n 1) "many" "one"))
```

```clew
n <- + n 1
label <- if (> n 1)
  "many"
  "one"
```

Rule 6, a `let` with its bindings one per line:

```lisp
(let ((w 640)
      (h 480))
  (* w h))
```

```clew
let
  \
    w 640
    h 480
  * w h
```

[CLEW_GRAMMAR.md](CLEW_GRAMMAR.md) works through each rule's fine points, with examples: which
line an item belongs to, when a block closes, what an assignment's value is, and what the printer
keeps in parentheses.

## Errors

The reader stops at the first error and reports its line and column:

| Error | Example |
|---|---|
| a tab in a line's indentation | a block line indented with a tab |
| a dedent to a column no open block uses | `a`, then `    b`, then `  c`: `c` is left of `b`'s block and right of `a` |
| a `)` outside parentheses | `f x)` |
| `\` with other items on its line | `let \` |
| `<-` or `<<-` with no value | `x <-` with no block under it |
| an operator with no value on a side | `x <- a +` |
| two values with no operator between, in an infix expression | `f a b + c`, `reduce + 0 xs` |
| a chained comparison | `a < b < c` |
| `=` after a line's head | `x = 1`: `<-` assigns, `==` compares |
| a block under an infix line | `a + b` with lines under it |

The text inside an item has the classic errors: an unclosed `(` or string, for instance. In an
`.ari` document, the error is reported at its line and column in the file.

## State and places

`<-` assigns to a place. The place says what is written:

| Place | Clew | Classic | Writes |
|-------|------|---------|--------|
| a name | `x <- 5` | `(<- x 5)` | the name, in this scope (`set`) |
| a state node | `@ui.page <- 2` | `(<- @ui.page 2)` | the node, typed (`state-put`): `@ui.page` is `(ref "ui.page")` |
| a node at a computed path | `@t.row.{i} <- 0` | `(<- @t.row.{i} 0)` | the node at the joined path: `@t.row.{i}` is `(ref "t.row" i)` |
| a list element | `row[0] <- 1` | `(<- row[0] 1)` | the element (`set-nth`): `row[0]` is `(at row 0)` |
| a dict entry | `cfg["w"] <- 640` | `(<- cfg["w"] 640)` | the entry (`set-attr`) |
| a cell of a list of lists | `raster[x, y] <- 0xFF` | `(<- raster[x, y] 0xFF)` | `raster[x][y]`: `(at raster x y)` |
| a voxel | `v[x, y, z] <- 1.0` | `(<- v[x, y, z] 1.0)` | the voxel, in this program's volume ([Volumes](#volumes)) |
| a mesh's point | `m["points"][i] <- (list 0 0 1)` | `(<- m["points"][i] (list 0 0 1))` | the point, or an entry of another array, in this program's mesh ([Meshes](#meshes)) |
| `(nth xs i)`, `(get-attr d k)` | `(nth row 0) <- 1` | `(<- (nth row 0) 1)` | the same, by its long name |

A string is a value, not a place: `"ui.page" <- 2` is a `TypeError` that names `@ui.page`
(Joe, 2026-12-20). `(state-put "ui.page" 2)` is the call, when a function is wanted.

`(ref seg ...)` reads a node. Its segments join with `.`, so `(ref "t" "row" 3)` reads `t.row.3`.
It reads the node's value as its type says, so an `int` node is an int and needs no `(int ...)`:

```lisp
(<- (ref "app.count") 0)
(<- (ref "app.count") (+ (ref "app.count") 1))
(if (> (ref "app.count") 10) (print "busy"))
```

```clew
(ref "app.count") <- 0
(ref "app.count") <- + (ref "app.count") 1
if (> (ref "app.count") 10)
  print "busy"
```

A state write through `<-` keeps the node's type when the value fits it, so a native's `double`
stays a `double`. Otherwise the node takes the value's own type: `int`, `double`, `bool` or
`std::string`. A list or dict is an error: write it with `state-set-tree` or `state-data-set`.
The developer guide's [Places](STATE_EXEC_DEVELOPER_GUIDE.md#places-----and-ref) section has the
rules.

`@ui.page` is shorthand for `(ref "ui.page")`, in clew and in classic text:

```lisp
(<- @app.count (+ @app.count 1))
(if (> @app.count 10) (print "busy"))
```

```clew printed
@app.count <- @app.count + 1
if @app.count > 10
  print "busy"
```

- The token after `@` is the path, as written: `@42` is `(ref "42")`.
- A segment in braces is a value: `@t.row.{i}` is `(ref "t.row" i)`, and a path held in a
  variable is `@{p}` (`@p` would read the node named `p`). Braces nest and may span lines:
  `@t.{@cur.key}.v`. What is inside reads as a clew line does, so `@t.row.{+ i 1}` adds.
- A path that isn't one token is a string, `@"a b"`, and a computed one is a list, `@(f x)`.
- `@` must touch what follows it: `@ x` is an error.
- Where a built-in takes a state path, `@x` is the path and nothing is read:
  `state-get @cfg` is `state-get "cfg"`, and `msg-send @jobs.inbox x` sends to `jobs.inbox`.
  Inside another expression it reads the node, so `state-get (or @cfg "ui.default")` reads
  `cfg` first. The grammar lists those arguments.
- In an `.ari` field, YAML refuses a plain value that starts with `@`. Quote it, as in
  `visible_when: '@ui.flag'`. A value that starts with `(` needs nothing.

The grammar's [State references](STATE_EXEC_GRAMMAR.md#state-references) section has the exact
rules.

## Indexing, groups, numbers and bits

Joe asked for these on 2026-12-20. They are in the reader both dialects share, so they work
inside parentheses as well:

```lisp
(<- (at raster x y) 255)
(<- (at cfg "w") 640)
(<- (ref "t.row" i) (at row 0))
```

```clew printed
raster[x, y] <- 255
cfg["w"] <- 640
@t.row.{i} <- row[0]
```

The same reader takes the sugar in classic text, and numbers in hex, octal or binary:

```lisp
(<- raster[x, y] 0xFF)
(<- mask (~ (<< 1 0o4)))
```

```clew
raster[x, y] <- 0xFF
mask <- ~(<< 1 0o4)
```

- `x[i]` is `(at x i)`: a list's element at an int index or a dict's entry at a string key,
  whichever `x` turns out to be. `x[i, j]` is `x[i][j]`. A volume takes its three at once,
  `v[x, y, z]` ([Volumes](#volumes)), and a mesh the name of an array first, `m["points"][i]`
  ([Meshes](#meshes)). The `[` touches what it indexes: `row [0]` is an error.
- Each index, and the inside of `{ }`, reads as a clew line: one item is that item, several are
  a call. So `row[+ i 1]` is `(at row (+ i 1))`, and `{f x}` is `(f x)` wherever a value goes.
- `0xFF`, `0o17` and `0b1010` are integers; a hex one is a 64-bit pattern, so
  `0xFFFFFFFFFFFFFFFF` is -1. `017` is an error: octal is `0o17`. The printer writes integers in
  decimal, so converting a file turns `0xFF` into `255`.
- C's operators are names: `<<`, `>>`, `&`, `|`, `^` and `~` for `shift-left`, `shift-right`,
  `bit-and`, `bit-or`, `bit-xor` and `bit-not`; `==` for `=`; `&&` and `||` for `and` and `or`.
  In parentheses they are prefix calls, like every call: `(<< x 4)`, `(| a b)`. On a line and in
  `[ ]` and `{ }` they are infix ([Operators](#operators)). `~x` is `(~ x)`.
- A comment inside `[ ]` or `{ }` is read, but converting the file refuses it: move it out.

## Volumes

A volume is a value: `v[x, y, z]` reads a voxel and `v[x, y, z] <- 1.0` writes one, so a filter can
be a program. `x` varies fastest. This one averages each voxel with its neighbours along x:

```clew
defun blur-x (v)
  out <- volume.copy v
  d <- volume.dims v
  for z (range d[2])
    for y (range d[1])
      for x (range 1 {d[0] - 1})
        out[x, y, z] <- {v[x - 1, y, z] + v[x, y, z] + v[x + 1, y, z]} / 3
  out
```

- A write changes the program's own volume, for every name that holds it, as `set-nth` changes a
  list. A volume read from the state tree is copied on the first write, so the stored one changes
  only when the program stores its own back: `state-data-set @ct v`. In an `.ari` document, a
  dataset's volume (`@data.ct.volume`) is put back with `data-put "ct" "volume" v`: `data.ct` is a
  read-only link, and what `state-data-set` writes under one is never read.
- A volume of floats reads floats and takes an int or a float. A volume of integers reads ints and
  takes only an int in its range: `v[0, 0, 0] <- 300` in a volume of `unsigned char` is a
  `ValueError`, neither clamped nor wrapped.
- An index outside the volume is an `IndexError`.
- `volume.new`, `volume.sample`, `volume.sub` and the rest of `volume.*` are in the guide's
  [standard library](STATE_EXEC_DEVELOPER_GUIDE.md#module-volume-14-functions).

## Meshes

A mesh is a value too. `m["points"]` is its points, `m["points"][i]` one of them, `(x y z)`, and
`m["points"][i, 0]` its x; `<-` writes each. This moves every point along its normal:

```clew
defun puff (m d)
  mesh.compute-normals m
  p <- m["points"]
  n <- m["normals"]
  for i (range (length p))
    for k (range 3)
      p[i, k] <- p[i, k] + n[i, k] * d
  m
```

- The arrays are `points`, `normals`, `colors`, `tangents`, `uvs`, `curvatures`, `functions` and
  `boundary`, with an entry a point; `lines`, `tris`, `quads`, `tets` and `hexs`, whose entries are
  the indices of points; and `materials`, with an entry a face.
- `p <- m["points"]` copies nothing: `p` is a view, and a write through either shows in the other.
  One point is a list of its own: `q <- p[0]` and then `q[0] <- 9` changes only `q`. To write one
  number of a point, name it in one place: `p[0, 0] <- 9`, or `p[0][0] <- 9`.
- `mesh.add m "tris" (list 0 1 2)` adds an entry, and `m["colors"] <- xs` replaces them all.
- An element names only points the mesh has: `mesh.add m "tris" (list 0 1 99)` in a smaller mesh is
  a `ValueError`. So add the points first.
- A write changes the program's own mesh, as it does a volume, and copies only the array written.
- `mesh.new`, `mesh.fill`, `mesh.merge` and the rest of `mesh.*` are in the guide's
  [standard library](STATE_EXEC_DEVELOPER_GUIDE.md#module-mesh-8-functions).

The grammar's [Indexing and groups](STATE_EXEC_GRAMMAR.md#indexing-and-groups) section has the
exact rules.

## Operators

Joe asked for these on 2026-12-20: C's operators infix, with Rust's precedence, and the prefix
call kept in parentheses "as a fallback and to keep consistency with the sexp dialect".

```lisp
(<- area (* w h))
(<- y (* (post++ x) 2))
(if (== (& n 1) 1)
  (print "odd"))
(<- mask (| (<< 1 bit) (& flags 0xFF)))
(print (+ a 1) (+ b 1))
(<- (at row (+ i 1)) (- (at row i) 1))
(<- ok (&& (< 0 i) (<= i n)))
(* (+ a b) c)
(<- title (.. name " (" kind ")"))
```

```clew printed
area <- w * h
y <- x++ * 2
if n & 1 == 1
  print "odd"
mask <- 1 << bit | flags & 255
print {a + 1} {b + 1}
row[i + 1] <- row[i] - 1
ok <- 0 < i && i <= n
{a + b} * c
title <- name .. " (" .. kind .. ")"
```

| Operators, tightest first | |
|---|---|
| `- x`, `~x` (before a value) | negate, invert the bits |
| `*` `/` `%` | multiply, divide, remainder |
| `+` `-` | add, subtract |
| `<<` `>>` | shift |
| `&` | bit-and |
| `^` | bit-xor |
| `\|` | bit-or |
| `..` | join strings, lists or byte strings; merge dicts |
| `<` `<=` `>` `>=` `==` `!=` | compare; they don't chain |
| `&&` | `and`, stopping early |
| `\|\|` | `or`, stopping early |

- Each binary operator is left-associative: `a - b - c` is `(a - b) - c`. `&`, `^` and `|` bind
  tighter than the comparisons, as in Rust and Python, so `n & 1 == 1` tests the low bit.
- **`..` joins** two or more strings, lists or byte strings of one kind, and converts nothing
  (Joe, 2026-12-25): `"n=" .. 5` is a TypeError. Make text of a value with `str` or `str-fmt`:
  `"n=" .. (str n)`, `str-fmt "n=%0" n`. On dicts it merges: `defaults .. options` is a new dict
  with both dicts' keys, a later dict's value winning, each key where it first appeared. A chain is one call, `a .. b .. c` is `(.. a b c)`, and
  `x + 1 .. s` joins `x + 1`, since every number operator binds tighter.
- **Where.** A line whose second item is an operator is one expression, and so is the value
  after `<-`. An operator further on makes the rest of the line the head's only argument:
  `print x + 1`, `if n & 1 == 1`, `return x * 2`. The same goes for each part of `[ ]` and the
  inside of `{ }`, in either dialect.
- **More than one argument.** After a head, an infix expression is the only argument. Group the
  others: `print {a + 1} {b + 1}`. `{ }` also groups inside an expression: `{a + b} * c`.
- **Parentheses stay prefix.** `(+ a b)` is a call as ever, and so is a line that starts with an
  operator: `+ n 1`. To pass an operator as a value, write the call in parentheses:
  `(reduce + 0 xs)`.
- **Over several lines.** An infix line has no block; inside `{ }` newlines are spaces.
- The printer writes a binary operator's call on two values infix wherever these rules read it
  back, and prefix inside parentheses.

The grammar's [Infix](STATE_EXEC_GRAMMAR.md#infix) section has the exact rules and errors.

## Increment and decrement

`++x` adds 1 to a place and gives the new value; `x++` adds 1 and gives the old one, as in C
(Joe, 2026-12-25). `--x` and `x--` subtract. The place is any place `<-` writes.

```lisp
(post++ hits)
(<- n (post++ i))
(<- n (++ i))
(post++ (ref "stats.hits"))
(post-- (at row i))
(<- total (+ total (at xs (post++ k))))
```

```clew
hits++
n <- i++
n <- ++i
@stats.hits++
row[i]--
total <- total + xs[k++]
```

- **Joined.** Write the `++` against its place, with no space: `x ++` is a call of `x`. They
  work in either dialect and inside parentheses: `(print i++)`.
- **Binding.** They bind tighter than every operator, an index tighter still: `++row[i]` steps
  the element, and `- x++` is `-(x++)`.
- **State.** `@stats.hits++` is one atomic update of the node, so two processes counting at once
  lose nothing. A node never written counts as 0.
- **Names.** `n++` changes `n` where it is bound, a global from inside a function too, and `n`
  must be bound already.
- Arguments run left to right, so `i++ + i++` has one answer.

The grammar's [Increment and decrement](STATE_EXEC_GRAMMAR.md#increment-and-decrement) section has
the exact rules.

## Scope: `<-` and `<<-`

`x <- v` binds `x` in the scope it runs in, as `set` does. In a function that is a local, and a
global of the same name keeps its value. To change a variable of an enclosing scope, use `<<-`:

```lisp
(<- calls 0)
(defun bump ()
  (<<- calls (+ calls 1)))
```

```clew printed
calls <- 0
defun bump ()
  calls <<- calls + 1
```

`<<-` assigns in the nearest scope around the current one that binds the name. When no scope
does, it is a `NameError`. At the top level of a program, a global is not around the current
scope, so use `<-` there.

`<<-` is infix as `<-` is (rule 5): `calls <<- calls + 1` reads as `(<<- calls (+ calls 1))`,
and so does `calls <<- + calls 1`.

`for` binds its variable in the scope it runs in, so the variable is still bound after the loop,
holding the last element.

## Surprises

- `(ref ...)` returns a value, not the node. Changing what it returned changes nothing in the
  tree, so `@t.l[0] <- 1` and `(nth (ref "t.l") 0) <- 1` are refused. Read the value into a
  name, change it, and write it back. To write a node under `t.l`, put the index in the path:
  `@t.l.{i} <- 1`.
- `state-get` returns a node's text and `ref` its typed value. A node written by `state-set` is a
  text node, so `ref` returns its text: `(state-set "n" 10)` then `(ref "n")` is `"10"`. After
  `@n <- 10`, `(ref "n")` is `10`.
- A quoted list is the program's own data, so `(nth '(1 2) 0) <- 9` is refused. Build the value
  with `list` or `dict`.
- Right after a head, `-` subtracts: `print - x` is `(- print x)`. Write `print (- x)` or
  `print {- x}`. And `-1` is a number, so `x -1` is the call `(x -1)`; `x - 1` subtracts.
- An operator as a value needs parentheses: `reduce + 0 xs` is an error, `(reduce + 0 xs)` isn't.

## Converting a file

The printer writes code as clew, or as s-expressions, so that it reads back as the same forms:

- `cvc exec --print clew -f script.sx` writes a script as clew, with its comments, and runs
  nothing. `--print sexp` writes it as s-expressions, and `--width N` sets the line width (96).
  The script is read in its own dialect, so `cvc exec --print sexp -f job.clew` turns a clew file
  back into s-expressions.
- `convert_source(text, from, opts)` in C++ (`printer.h`) does the same for any text.
- `(unparse code "clew")` in a program, and `print_source` or `to_clew` in C++, write one form.
  A form holds no comments, so these write none.

Converting a text keeps its comments where they were among the forms:

- A comment on a line of its own stays on a line of its own, before the same form, element or
  block line, at its indent. One after a list's last element stays after it, before the `)` in
  s-expressions.
- A comment at the end of a line stays at the end of the line of the item it followed. In clew, a
  comment after a line's last item follows the whole line, so as s-expressions it goes after the
  line's `)`: `f a ; why` becomes `(f a) ; why`.
- A comment after a form that clew writes over several lines goes at the end of the form's last
  line. That line is the last of its block, so converted back the comment follows the block's
  last form, inside the form it followed, before its `)`.
- A comment between a list's `(` and its head goes before the list.
- A run of blank lines between two lines is kept as one blank line, a comment's line included.
  Blank lines at the end of a block, with no comment after them, are dropped.
- A list with a comment in it is never written on one line, and an assignment with one in it is
  written `t <-` with the value on the next line.

Converting a text also keeps each literal as it was written. A number keeps its base and digits:
`0xFF`, `0o17`, `0b1010`, `1.50`, `1e3` and `1000000.0` stay so, and don't become `255`, `15`,
`10`, `1.5`, `1000.0` and `1e+06`. `#t` and `true` stay as they were, and so do `#f`, `false` and
`nil`. A string keeps its escapes (`"\x41"` doesn't become `"A"`), and one written over two lines
stays over two lines. Only a path's text is the path's: `(ref "a.b")` is written `@a.b`. An `.ari`
document's clew runs as s-expressions written the same way. A template's placeholder that stands
alone, as in `on: shell-open {i}`, stays `{i}` both ways, since the template fills it in before
the text runs; read as code it would be the group, `i`.

The converter checks what it writes: the result must read back, in its dialect, as the same forms
with the same comments in the same order, each literal written as it was. If it doesn't, the
converter fails rather than drop a comment or change a literal. That happens only for a comment more than 64 blocks deep, where the printer writes lists
on one line. Converting the result back gives the same text, once blank lines are counted as one.

`ari fmt` does the same for `.ari` documents, in place:

- `ari fmt doc.ari` writes each of the document's programs again, in the dialect it is in. Its
  programs are the texts of its program blocks (`functions:`, `init:`, `on_tick:`, `on_key:`,
  `on_pointer:`, `on_signal:`, and each test of `tests:`), the code inside its tests (a test
  map's `run:`, a step's `run:`, and a `wait:` step's expression), its handlers and predicates
  (`on:`, `on_click:`, `visible_when:`, ...), and each text tagged `!clew`. A widget's other
  fields, and a step's keys, text, targets and numbers, are left alone unless one is tagged
  `!clew`.
- `ari fmt --to clew doc.ari` writes the programs in clew and adds `dsl: clew` after
  `meta:`, or before the first key if there is no `meta:`. A `dsl: sexp` line becomes
  `dsl: clew`.
- `ari fmt --to sexp doc.ari` writes every program as s-expressions. It removes the `dsl: clew`
  line, or sets it to `sexp` when the line has a comment, and drops each `!clew` tag.
- `--check` writes nothing: it names each file that would change and exits 1 if any would.
  `--stdout` writes one file's result to standard output. `--width N` counts the file's columns
  (100): a text indented 4 columns is written 96 wide.

Only the programs change, and the `dsl:` line. YAML comments, key order, quoting and every other
field stay as they are, byte for byte:

- A literal block (`|`) keeps its header and its indentation, so `|-` stays `|-`.
- A one-line text stays on one line when it fits, quoted as it was. A plain one is single-quoted
  when YAML would read it as something else: `init: (- 5 3)` becomes `init: '- 5 3'`, since a
  plain `- 5 3` is a list's item. A text that no longer fits on one line becomes a literal block,
  2 columns in from its key.
- A text fmt can't place is left as written, and fmt names it: a folded block (`>`), a plain or
  quoted text over several lines, a block with an explicit indentation indicator, or a text that
  doesn't read in its dialect. Converting, fmt leaves the whole file as written instead, since a
  text left as it was would be read in the new dialect.

fmt checks a file before it writes it. YAML must read the result as the same document: every
node, key, tag and text as before, but the `dsl:` line, the dropped tags and the programs, each of
which must read as what fmt wrote. Each program also passes the converter's own check.

Converted to clew and back, a document is its original formatted, but for two things. A one-line
program that clew writes over several lines stays a literal block, and a comment after a form that
clew writes over several lines comes back inside it (above). One conversion each way settles the
text: converting it again gives the same clew. The one exception is a one-line program that fits
in clew but not as s-expressions: converted back, it becomes a literal block, and it stays one in
clew. After that round the text is settled. Every `.ari` file in this repository converts both
ways and loads as the same programs each way, its handlers and predicates included
(`ariadne_fmt_test`).

The printer lays a form out the same way in both spellings:

- A list goes on one line when the line fits in the width.
- A list that doesn't fit keeps its head and first arguments on the line, and puts each other
  argument on a line of its own, 2 columns deeper: two for `defun` and `for`, none for `begin`
  and `try`, one for most forms. A call whose arguments all fit on the line except a long last
  one puts that one below.
- In clew, a body form (`defun`, `lambda`, `let`, `if`, `for`, `while`, `begin`, `try`,
  `catch`) whose body holds a call is written as a block, one call a line, even when it would fit
  on one line. `if (> n 10) 10 n` stays on one line.
- `(<- t v)` and `(<<- t v)` are written infix. `(quote x)` is `'x`, and `(ref "p")` is `@p`.
- Shapes that a clew line can't stand for keep their parentheses: `()`, a one-element `(f)`,
  `'x`, `@x`, and a list whose second element is `<-` or `<<-`, such as `(x <- y)`.

```lisp
(defun average (xs)
  (<- total (collections.reduce (lambda (a b) (+ a b)) xs 0))
  (if (= (length xs) 0) 0 (/ total (length xs))))
```

```clew printed
defun average (xs)
  total <- collections.reduce (lambda (a b) (+ a b)) xs 0
  if (= (length xs) 0)
    0
    total / (length xs)
```

The `if` is a block because its else branch is a call. `collections.reduce` isn't a body form, so
its `lambda` stays inside parentheses on the line.

Strings are written with escapes (`\n`, `\t`, `\"`, `\\`), and a float always reads back
as a float, so `2.0` stays `2.0`. A value that has no text, such as a closure or a dict, can't be
printed. The grammar's [Printing](STATE_EXEC_GRAMMAR.md#printing) section has the details.

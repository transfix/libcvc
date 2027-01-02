# state_exec Developer Guide

## Overview

`state_exec` is a sandboxed S-expression DSL engine built on top of
`cvc::state`.  Programs execute as lightweight processes managed by a
scheduler, with full support for process control, inter-process messaging
via the shared state tree, distributed execution across nodes, and process
migration.

This guide walks through every major subsystem with working C++ examples
you can drop directly into a test or application.

Each scheduler steps its processes on one thread at a time. The design for running programs on
several threads is in [STATE_EXEC_THREADED.md](STATE_EXEC_THREADED.md) (adopted; its Stages 0, 1 and
S, and Stage 2's first two parts, S2a and S2b, are built): execution groups, each one scheduler
stepped by one thread at a time, run in parallel on a shared worker pool, added in stages. Stage 0
fixed what a second thread would race on: read-only built-in exception classes, an isolating copy on
the data channel, pinned state-tree lookups and a single-node `state-delete`, a root per watch, and
`stop()` and `post_control` from any thread. Stage 1a built the groups and the app's fork-join pool,
a cycle registry and `math.random` stream per scheduler, one pid source per app, the pump owner,
provider kinds, and pycvc's `ExecPool` ([Execution Groups and the
Pool](#execution-groups-and-the-pool)); Stage 1b gave Ariadne's isolated documents groups of their
own. Stage S lets a pick run several steps ([Runs](#runs-several-steps-a-pick-slice_steps)). S2a
built continuous mode, groups pumped whenever they have work ([Continuous mode](#continuous-mode)),
the split kernel pools and the long-step monitor. S2b built the router, messages and process control
across groups ([Messages and control across groups](#messages-and-control-across-groups)), and the
owner rule ([Process Lifecycle](#process-lifecycle-from-dsl)). Stage 3's S3a built the move core,
which moves a live process from one group to another with its pid ([Moving a process between
groups](#moving-a-process-between-groups)); S3d, Ariadne's parallel actions
(`docs/ARIADNE.md` 2.5); and S3b, isolated spawns: `(spawn-isolated ...)` children in a host's
spawn set ([Isolated spawns](#isolated-spawns-spawn-isolated)). The pool's moves (S3c) are to
come. Which scheduler each host and Ariadne lane runs, and which settings choose what, is in
[Which Scheduler Runs a Program](#which-scheduler-runs-a-program).

---

## Table of Contents

1. [Quick Start](#1-quick-start)
2. [The DSL Language](#2-the-dsl-language)
3. [Running Programs](#3-running-programs)
4. [Process Management](#4-process-management)
5. [The State Tree](#5-the-state-tree)
6. [Inter-Process Messaging](#6-inter-process-messaging)
7. [Resource Limits & Policies](#7-resource-limits--policies)
8. [Distributed Execution](#8-distributed-execution)
9. [Process Migration](#9-process-migration)
10. [Access Control Model](#10-access-control-model)
11. [Standard Library](#11-standard-library)
12. [Gotchas & Pitfalls](#12-gotchas--pitfalls)
13. [Architecture Reference](#13-architecture-reference)

---

## 1. Quick Start

### Minimal "Hello World"

```cpp
#include <cvc/state/state_exec/scheduler.h>
#include <iostream>

using namespace cvc::state_exec;

int main() {
    scheduler sched;

    // Submit a program — returns a process ID
    int pid = sched.execute(std::string("(+ 40 2)"));

    // Run all processes to completion
    auto results = sched.run();

    // Retrieve the result
    auto& val = results[pid];
    std::cout << std::get<int64_t>(val.v) << "\n";   // prints 42
}
```

### Fibonacci with Named Process

```cpp
scheduler sched;

execute_options opts;
opts.name = "fibonacci";
opts.uid  = "alice";

int pid = sched.execute(std::string(R"(
    (begin
      (defun fib (n)
        (if (<= n 1) n
          (+ (fib (- n 1)) (fib (- n 2)))))
      (fib 10))
)"), opts);

auto results = sched.run();
// results[pid] == 55
```

---

## 2. The DSL Language

The full syntax (literals, escapes, Unicode rules) is specified in
[STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md).

### Types

| Type | Literal examples | C++ variant tag |
|------|-----------------|-----------------|
| Integer | `42`, `-7` | `int64_t` |
| Float | `3.14`, `1e-5` | `double` |
| String | `"hello"` | `std::string` |
| Bytes | `b"\x00\xff"` | `bytes_value` |
| Boolean | `true`, `#t`, `false`, `#f` | `bool` |
| Symbol | `x`, `my-func` | `symbol` |
| Nil | `nil` | `std::monostate` |
| List | `(1 2 3)` | `list_ptr` |

### Special Forms

| Form | Syntax | Description |
|------|--------|-------------|
| `set` | `(set x 42)` | Bind a variable |
| `<-` | `(<- place value)` | Assign: a name as `set` does, a state node typed, or a list or dict element. Returns the value; see [Places](#places-----and-ref) |
| `<<-` | `(<<- name value)` | Assign `name` in the nearest enclosing scope that binds it, not this one |
| `++`, `--` | `(++ place)`, `++x` | Add or subtract 1 at a place `<-` writes; returns the new value ([Increment and decrement](STATE_EXEC_GRAMMAR.md#increment-and-decrement)) |
| `post++`, `post--` | `(post++ place)`, `x++` | The same; returns the old value |
| `ref` | `(ref seg ...)` | The state node at the path its segments join to, read typed: an `int` node is an int. `@path` is `(ref "path")` |
| `defun` | `(defun name (params...) body...)` | Define a named function |
| `lambda` | `(lambda (x y) (+ x y))` | Anonymous function |
| `if` | `(if cond then [else])` | Conditional; more than one else form is an error |
| `begin` | `(begin e1 e2 ... en)` | Sequence; returns last value |
| `and` | `(and a b ...)` | Evaluates left to right and stops at the first falsy value: `#f` there, else the last value (`#t` with none). The rest aren't evaluated. Passed as a value (`(apply and lst)`), `and` is a function of arguments already evaluated |
| `or` | `(or a b ...)` | Evaluates left to right and stops at the first truthy value, which it returns; `#f` when none is. As a value, a function like `and` |
| `while` | `(while cond body...)` | Loop while condition is true; the body forms run in order, as a `begin`; the loop's value is nil (or `break`'s) |
| `for` | `(for x collection body...)` | Iterate over a list or generator; the body forms run in order, as a `begin` |
| `let` | `(let ((x 1) (y 2)) (+ x y))` | Local bindings |
| `quote` | `(quote (1 2 3))` | Return expression unevaluated |
| `return` | `(return expr)` | Early return from the function it is in |
| `break` | `(break)` or `(break expr)` | Exit nearest `while`/`for` loop |
| `try` | `(try body... (catch (Type e) handler...)... (finally cleanup...))` | Catch exceptions; see [Exceptions](#exceptions) |
| `raise` | `(raise exc)` or `(raise)` | Raise an exception; bare, re-raise the one a handler handles |
| `yield` | `(yield expr)` | Produce a value from a generator |
| `defmacro` | `(defmacro name (params) template)` | Macro definition |
| `eval` | `(eval expr)` | Evaluate a quoted expression |
| `defclass` | `(defclass Name ...)` | OOP class definition |
| `root` | `(root)` | Returns the root expression |
| `super` | `(super self method args...)` | Call parent class method |

`with-lock` is not a special form: it is the lock form the intrinsics bind, recognized by what
its name is bound to ([Locks](#locks-with-lock)).

Extra arguments are an error, not ignored: `(if c a b d)`, `(return a b)`, `(yield a b)` and
`(break a b)` throw, naming the form. Until 2026-10 `while` and `for` ran only their first body
form and `if` dropped forms after its else branch, silently; scripts that wrapped a loop body in
`(begin ...)` behave exactly as before.

### Places: `<-`, `<<-` and `ref`

`<-` assigns to a place and returns the value. What it does depends on the place:

| Place | Example | Stands for |
|-------|---------|------------|
| a name | `(<- x 5)` | `(set x 5)`: binds `x` in this scope |
| `@path` | `(<- @ui.page 2)` | `(state-put "ui.page" 2)` |
| `@path` with `{ }` segments | `(<- @t.row.{i} 0)` | `(state-put "t.row.<i>" 0)` |
| `(ref seg ...)` | `(<- (ref "t" "row" i) 0)` | `(state-put "t.row.<i>" 0)` |
| `x[i, ...]`, `(at x i ...)` | `(<- row[0] 1)`, `(<- cfg["w"] 640)` | `(set-at row 0 1)`: `set-nth` on a list, `set-attr` on a dict |
| `v[x, y, z]` | `(<- v[0, 0, 0] 1.5)` | `(set-at v 0 0 0 1.5)`: a voxel of a volume ([below](#module-volume-14-functions)) |
| `m["points"][i]`, `m["points"][i, 0]` | `(<- m["points"][0] (list 1 2 3))` | `(set-at m "points" 0 (list 1 2 3))`: an entry of a mesh's array, or a number of it; `(<- m["points"] xs)` is the whole array ([below](#module-mesh-8-functions)) |
| `(nth xs i)` | `(<- (nth row 0) 1)` | `(set-nth row 0 1)` |
| `(get-attr d k)` | `(<- (get-attr cfg "w") 640)` | `(set-attr cfg "w" 640)` |

`x[i][j]` is the place `x[i, j]`: `(<- x[i][j] v)` is `(set-at x i j v)`, which writes in `x` itself
even where reading `x[i]` gives a copy, as a mesh's point.

A string is not a place: `(<- "ui.page" 2)` is a `TypeError` that says to write `@ui.page`
(Joe, 2026-12-20; until then it wrote the node).

`(ref seg ...)` reads the node at the path its segments join to: `(ref "t" "row" 3)` reads
`t.row.3`. A segment is a string or an integer. It stands for `(state-ref PATH)`, and a missing
node is nil.

```lisp
(<- @app.count 0)                    ; an int node
(<- (ref "app.count") (+ (ref "app.count") 1))
(ref "app.count")                    ;; => 1, an int: no (int ...) needed
(<- (ref "app" "rows" 2) "third")    ; app.rows.2
(defun bump () (<<- calls (+ calls 1)))
```

**`@path`** is the reader's shorthand for `ref`: `@app.count` reads as `(ref "app.count")`.
The token after `@` is the path as written, so `@42` is `(ref "42")`. A path that isn't one token
is a string, `@"a b"`, and a computed one is a list, `@(f x)`. A segment in braces is a value:
`@t.row.{i}` is `(ref "t.row" i)`, and `@{p}` reads the node whose path is in `p` (`@p` reads the
node named `p`). `@` must touch what follows it. In an `.ari` field, YAML refuses a value that starts with `@`, so quote it:
`visible_when: '@ui.flag'`.
[STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#state-references) has the rules.

```lisp
(<- @app.count (+ @app.count 1))     ; the same as the second line above
(if (> @app.count 10) (print "busy"))
```

**Typed state.** `state-put` writes text and type together, where `state-set` stores text. A
node keeps its type when the new value fits it: an int in an integer or float node, a float in
a float node, a bool in a `bool` node, a one-character string in a `char` node. In a `bool`
node, nil is false too. Otherwise the node takes the value's own
type:

- an int is `int`, or `int64` beyond an `int`;
- a float is `double`, in its shortest round-trip text;
- `true` is `bool`, stored as `1`;
- a string is `std::string`, and nil is the empty string.

So a native's declared type survives a DSL write. A list or dict is a `TypeError`: write a
subtree with `state-set-tree`, or the whole value on the data channel with `state-data-set`.
`state-ref` reads the type back: a `bool` node is a bool, an integer node an int, a float node a
float, and anything else its text.

**`<<-`** starts at the scope that encloses the one it is in, and assigns the name in the first
scope that binds it. When no scope binds it, it is a `NameError`. At the top level of a program
the global scope is the one it is in, so `<<-` there doesn't reach a global. A name bound in a
read-only scope, such as the stdlib's `math.sqrt`, is a `RuntimeError`; shadow it with `<-`
instead.

**What is refused.** These are `TypeError`s, raised before anything is evaluated:

- A place whose container is a state read: `(<- (nth (ref "t.l") 0) 1)`. The read returns a new
  value each time, so the node would not change. Read it into a name, change that, and write it
  back.
- A place whose container is a quoted literal: `(<- (nth '(1 2) 0) 9)` would change the
  program's own list.
- Any other list as a place, such as `(<- (f x) 1)`.

**What the forms call.** A state place calls `state-put` and `ref` calls `state-ref`, as the
environment binds them. Each form takes exactly the steps of the call it stands for. An
environment that doesn't bind the function has no such form: `(<- @a 1)` there is a
`NameError` (`<-: calls state-put, which isn't bound here`). Sandboxes therefore keep their
rules:

- Ariadne's predicates bind `state-ref` and not `state-put`. They allow `<-` of a name and
  `ref`, but not `<<-`.
- A relay's client programs gate `state-put` as they gate `state-set`.
- A WASM guest's `state-put` is a state write.

In the clew dialect, `x <- v` on a line reads as `(<- x v)`
([CLEW.md](CLEW.md)).

### Built-in Functions

**Arithmetic:** `+`, `-`, `*`, `/`, `%`
**Bits:** `bit-and`, `bit-or`, `bit-xor` (two or more ints), `bit-not`, `shift-left`, `shift-right`
(an int and a shift of 0 to 63), on ints as 64-bit two's complement. `shift-right` keeps the sign
(it rounds down); `shift-left` drops the bits past 64. A float is a `TypeError`
**Comparison:** `<`, `>`, `<=`, `>=`, `=`, `!=` (`<` and the rest by exact value, an int against a
float too, and false with NaN)
**Logic:** `not`, `and`, `or`
**String:** `str` (convert to string), `str-concat`, `str-fmt` ([below](#type-conversion)),
`url-encode`, `url-decode`
**JSON:** `json-parse`, `json-encode` ([below](#json))
**Code:** `parse` (text to code; `(parse text "clew")` reads clew, [CLEW.md](CLEW.md)), `unparse`
(code to text that reads back, as s-expressions or clew: `(unparse code "clew")`;
[STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#printing))
**Join:** `..` joins two or more strings, lists or byte strings of one kind into a new one, or
merges dicts, and converts nothing: `(.. "a" "b")` is `"ab"`, `(.. (list 1) (list 2))` is `(1 2)`,
and `(.. "n=" 5)` is a `TypeError`. A dict merge keeps each key where it first appeared, with the
last dict's value for it: `(.. (dict "w" 1 "h" 2) (dict "h" 3))` holds `"w"` 1, then `"h"` 3. No argument
changes, and a list or dict inside one is shared, not copied. Clew writes it infix, `"a" .. "b"` ([CLEW.md](CLEW.md#operators)); `str-concat`
converts its arguments
**List:** `list`, `car`, `cdr`, `cons`, `nth`, `set-nth`, `length`, `append`, `slice`, `del-nth`.
`(append l x)` adds `x` to the end of `l` in place, as one element, and gives `l`, as Python's
`list.append` does. A list `x` is one element: `(append (list 1) (list 2 3))` is `(1 (2 3))`.
To join lists, `(collections.flatten (list a b))` ([below](#module-collections-13-functions)).
**Dict:** `dict`, `get-attr`, `set-attr`, `del-attr`
**Steps:** `(incr-at x i ... delta)` adds `delta` to the number at `x[i ...]`, stores the sum
there as `set-at` does and returns it; `fetch-incr-at` returns the number that was there.
`++x[i]` and `x[i]++` call them.
**Type:** `is-null`, `is-list`, `type-of`, `generator?`, `is-int`, `is-float`, `is-string`
**Conversion:** `int` (to integer), `float` (to float), `bool` (to a bool, as C converts)
**I/O:** `print`
**Generator:** `generator`, `next`, `range`, `collect`, `gen-done?`
**OOP:** `send` (method dispatch), `apply`
**Errors:** `error`, `assert` ([Exceptions](#exceptions))
**Hashing and secure randomness:** `sha256`, `sha256-hex`, `random-token` (below)
**Stdlib:** `string.*`, `bytes.*`, `math.*`, `collections.*`, `volume.*`, `mesh.*`, always loaded ([§11](#11-standard-library))

`apply`, `send` and `collections.map`/`filter`/`reduce` call a native function or a DSL
function alike. A DSL function runs as the program's own frames on the same evaluator
(`call_function()` in `data_job.h`; see §11, "Sliced work"):

```lisp
(apply (lambda (a b) (* a b)) (list 6 7))        ;; => 42
(set o (dict "__class__" (dict "inc" (lambda (self x) (+ x 1)))))
(send o "inc" 41)                                ;; => 42
```

#### Hashing and Secure Randomness

```lisp
(sha256-hex "abc")      ;; => "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
(sha256 "abc")          ;; => the same digest as 32 bytes
(random-token 32)       ;; => 43 characters of unpadded base64url, e.g. "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk"
(random-token 16 "hex") ;; => 32 lowercase hex digits
```

- `(sha256 x)` and `(sha256-hex x)` hash a string's UTF-8 bytes or a bytes value's octets, and
  return the SHA-256 digest as 32 bytes or as 64 lowercase hex digits. Any other argument is a
  `TypeError`. They are libcvc's own SHA-256 (`cvc::sha256_hex`, `state_blob_store.h`), so they
  need no crypto library, and they hash the whole input in one step.
- `(random-token nbytes [encoding])` returns `nbytes` (1..256, `kRandomTokenMaxBytes`) from the
  operating system's CSPRNG as text: unpadded base64url (RFC 4648 §5, the default, with the
  alphabet `A-Z a-z 0-9 - _`) or `"hex"`. The bytes come from `getentropy` on Linux, macOS and
  other POSIX systems, `crypto.getRandomValues` under Emscripten (its `getentropy`), and
  `rand_s` on Windows. A count outside 1..256 or an unknown encoding is a `ValueError`, and a
  non-integer count a `TypeError`. `math.random` is not a CSPRNG; use `random-token` for
  secrets, nonces and verifiers.
- A device-pairing or PKCE flow draws a secret verifier, sends only its hash first, and proves
  it holds the verifier later:

  ```lisp
  (set verifier (random-token 32))
  (set verifier-hash (sha256-hex verifier)) ;; sent when pairing starts; verifier when it ends
  ```

- None of the three is in Ariadne's read lane (`bind:`, `visible_when:`). Its environment is an
  allowlist, and `random-token` would make a predicate nondeterministic. The `init:` and action
  lanes have all three.

#### Surprises

- `and` and `or` short-circuit: `(and (net-auth-has? "txwtf") (load-home))` runs `load-home` only
  with a credential. Until 2026-10 they were plain functions and evaluated every argument.
- `false` and `#f` are the bool false, and `nil` is no value: `(= #f nil)` is false, and
  `(is-null #f)` is false. A condition takes both as false (`if`, `when`, `and`, `or`, `not`),
  and so does `(bool x)`. Until 2026-12 the reader read `#f` and `false` as nil.
- `str` of a string is the string itself: `(str "abc")` is `"abc"`. Until 2026-12 it came back
  quoted, as `print` shows it; `(unparse s)` still gives that form. A list's strings print quoted
  either way: `(str (list "a"))` is `"(\"a\")"`.
- `(int s)` and `(float s)` read the whole string: `(int "12abc")` is a `ValueError`. Until 2026-12
  they read what they could, so it was 12, and `(int "0xFF")` was 0.
- `/` always gives a float: `(/ 7 2)` is `3.5`, and `(/ 6 3)` is the float 2 (`is-float` is true;
  it prints as `2`). For a whole quotient use `(math.floor (/ 7 2))` (`3`, an int) or
  `(int (/ 7 2))`, which truncates toward zero; `%` is the remainder.
- `(<- x v)` in a function binds a local `x`, as `set` does. Use `<<-` to change an enclosing
  scope's `x` (§12.11).
- `ref` and `<-` on a state path read and write typed values; `state-get` and `state-set` read
  and write text. `(state-set "n" 10)` makes a text node, so `(ref "n")` is `"10"`, while
  `(<- @n 10)` makes an `int` node, so `(ref "n")` is `10`. `@n` is `(ref "n")`, so the same
  holds for it.
- `collections.map`, `filter` and `reduce` take the list first, then the function:
  `(collections.map (list 1 2 3) (lambda (x) (* x x)))`.

#### Type Conversion

```lisp
;; Convert to integer — truncates floats, parses strings
(int 3.7)       ;; => 3
(int "123")     ;; => 123
(int "0xFF")    ;; => 255: the reader's number syntax (0x, 0o, 0b, exponents)
(int " 42\n")   ;; => 42: spaces around the number are skipped
(int "08")      ;; => 8: leading zeros are decimal in text (a date's or a time's part)
(int "2.5")     ;; => 2, as (int 2.5)
(int true)      ;; => 1

;; Convert to float — widens integers, parses strings
(float 5)       ;; => 5.0
(float "3.14")  ;; => 3.14
(float "inf")   ;; => inf
(float true)    ;; => 1.0

;; Convert to bool — as C does, and a bool's own text reads back as that bool
(bool 0)        ;; => #f
(bool "")       ;; => #f
(bool "#f")     ;; => #f  ("false" too; any other non-empty string is #t)
(bool (list))   ;; => #f

;; Convert to string — a string is itself; anything else prints as the reader reads it back
(str 42)        ;; => "42"
(str 0.1)       ;; => "0.1": a float's shortest exact text
(str #f)        ;; => "#f"
(str "abc")     ;; => "abc"

;; Type predicates
(is-int 42)       ;; => true
(is-int 3.14)     ;; => false
(is-float 3.14)   ;; => true
(is-float 42)     ;; => false
(is-string "hi")  ;; => true
(is-string 42)    ;; => false
```

Conversion errors throw a runtime error (e.g., `(int "abc")` fails, and so does `(int nan)` or
an int of a float outside the int range).

Text goes through `str` and back unchanged: `(int (str n))` is `n`, `(float (str x))` is `x`
(NaN aside, which equals nothing), `(bool (str b))` is `b`, and `(str (str s))` is `s`.

`(str-fmt format arg...)` puts its arguments into `format` at `%0`, `%1` and on (counted from 0,
as `nth` counts), each as `str` writes it:

```lisp
(str-fmt "%0 of %1 (%2%%)" 3 4 75)   ;; => "3 of 4 (75%)"
(str-fmt "%1, %0" "Ada" "Lovelace")  ;; => "Lovelace, Ada"
(str-fmt "50% done")                 ;; => "50% done"
```

`%%` is a `%`, and a `%` not followed by a digit stays as written. A marker can repeat, and an
argument no marker names is left out. A marker past the last argument is a `ValueError`. The
markers don't use braces: a `.ari` template replaces `{name}` with its `include:` arguments
before the program is read.

#### JSON

`json-parse` reads JSON text (a string, or bytes such as an HTTP reply's body) into values, and
`json-encode` writes values as JSON text. Both run as data jobs (see
[Deep data on the executor](STATE_EXEC_GRAMMAR.md#deep-data-on-the-executor)), so a large
document is read or written a slice per step.

```lisp
(json-parse "{\"name\": \"ada\", \"tags\": [1, 2.5, true, null]}")
;; => {"name": "ada", "tags": (1 2.5 #t nil)}
(json-encode (dict "name" "ada" "n" 3))      ;; => "{\"name\":\"ada\",\"n\":3}"
(json-encode (list 1 (dict)) true)          ;; => "[\n  1,\n  {}\n]"
(json-encode (list 1) 4)                    ;; four spaces a level
```

| JSON | value | back to JSON |
|---|---|---|
| object | dict, keys in document order | an object, keys in the dict's order |
| array | list | an array |
| string | string | a string: `"`, `\` and control characters escaped, other text as UTF-8 |
| number without a fraction or exponent | int, when it fits in 64 bits; otherwise a float | digits |
| any other number | float | its shortest round-trip form, with `.0` when it has neither a point nor an exponent |
| `true`, `false` | the bools | `true`, `false` |
| `null` | nil | `null` |

- **A repeated key** keeps its first place and takes its last value, as JavaScript's
  `JSON.parse` and Python's `json.loads` do: `{"a": 1, "b": 2, "a": 3}` is `{"a": 3, "b": 2}`.
- **Big numbers.** An integer outside 64 bits reads as a float, as JavaScript reads it, so it is
  exact only up to 2^53. A number too large for a float (`1e999`) is an error.
- **Text.** A byte that is not part of valid UTF-8, or a `\u` escape of a lone surrogate (a
  truncated emoji), becomes U+FFFD, so one bad character doesn't lose a whole reply.
  `json-encode` refuses a string that isn't valid UTF-8.
- **Errors.** Malformed text is a `ValueError` whose message names the line and column (in code
  points), with `line`, `col` and `offset` (in bytes) as fields:
  `(try (json-parse text) (catch (ValueError e) (get-attr e "line")))`. A raw control
  character in a string is malformed too.
- **Depth.** Lists and dicts nest at most 512 levels (`kJsonMaxDepth`), in both directions.
  Deeper input is a `ValueError`, found without recursion.
- **What JSON can't hold.** `json-encode` raises a `TypeError` for a symbol, function, bytes,
  generator or data object, and a `ValueError` for `nan` or an infinity, or a list or dict that
  contains itself. A value held twice is written twice. The indent is `true` (2 spaces), `nil`
  or 0 (compact), or 1 to 10 spaces.
- **`false` and `#f` encode as `false`**, and nil as `null`.
- **Limits.** What `json-parse` builds and what `json-encode` writes are held to the per-call
  allocation limit (`limits.max_alloc_bytes`, a `MemoryError` past it).

The C++ jobs are `make_json_parse_job` and `make_json_encode_job` (`data_job.h`).

### Example Programs

Each of the first two is followed by the same program in clew ([CLEW.md](CLEW.md)), as the
printer writes it (`(unparse code "clew")`, `cvc exec --print clew`).

```lisp
;; Factorial
(begin
  (defun fact (n)
    (if (<= n 1) 1
      (* n (fact (- n 1)))))
  (fact 10))
;; => 3628800
```

```clew printed
begin
  defun fact (n)
    if n <= 1
      1
      n * (fact (- n 1))
  fact 10
```

```lisp
;; Map over a list using for-loop: append adds each square as one element
(begin
  (set result (list))
  (for x (list 1 2 3 4 5)
    (set result (append result (* x x))))
  result)
;; => (1 4 9 16 25)
```

```clew printed
begin
  set result (list)
  for x (list 1 2 3 4 5)
    set result (append result (* x x))
  result
```

```lisp
;; Producer-consumer via state tree
;; Process 1 writes, Process 2 reads
(state-set "shared.counter" "0")
```

### Generators and Lazy Sequences

Generators produce values lazily — one at a time, on demand.  They are first-class
values and can be consumed with `(next gen)`, iterated with `(for x gen body)`,
or materialised with `(collect gen)`.

#### Creating Generators

**From a closure with `yield`:**

```lisp
;; A generator that yields 1, 2, 3
(set g (generator (lambda ()
  (yield 1)
  (yield 2)
  (yield 3))))
```

**From `range`:**

```lisp
(range 5)         ;; yields 0, 1, 2, 3, 4
(range 2 8)       ;; yields 2, 3, 4, 5, 6, 7
(range 0 10 3)    ;; yields 0, 3, 6, 9
```

#### Consuming Generators

```lisp
;; Pull one value at a time
(set g (range 3))
(next g)           ;; => 0
(next g)           ;; => 1
(next g)           ;; => 2
(next g)           ;; => nil (exhausted)

;; Check if exhausted
(gen-done? g)      ;; => true

;; Iterate with for
(for x (range 5)
  (print x))       ;; prints 0 1 2 3 4

;; Materialise all values into a list
(collect (range 5))  ;; => (0 1 2 3 4)
```

#### Generator Patterns

**Filter — yield only values matching a predicate:**

```lisp
(set evens (generator (lambda ()
  (for x (range 10)
    (if (= (% x 2) 0)
      (yield x) nil)))))
(collect evens)  ;; => (0 2 4 6 8)
```

**Map — transform each value:**

```lisp
(set squares (generator (lambda ()
  (for x (range 5)
    (yield (* x x))))))
(collect squares)  ;; => (0 1 4 9 16)
```

**Take-N with `break` — consume only the first N values:**

```lisp
(set taken (list))
(for x (range 1000)
  (if (>= (length taken) 4)
    (break nil)
    (append taken x)))
taken  ;; => (0 1 2 3)
```

**Accumulator — running sum:**

```lisp
(set running-sum (generator (lambda ()
  (let ((total 0))
    (for x (range 1 6)
      (begin
        (set total (+ total x))
        (yield total)))))))
(collect running-sum)  ;; => (1 3 6 10 15)
```

**Infinite-style with while + yield:**

```lisp
(set counter (generator (lambda ()
  (let ((n 0))
    (while (< n 1000)
      (begin (yield n)
             (set n (+ n 1))))))))
;; Consume lazily with break
(for x counter
  (if (= x 5) (break x) nil))  ;; => 5
```

### The `break` Statement

`break` exits the nearest enclosing `while` or `for` loop.

```lisp
;; Exit with no value (loop evaluates to nil)
(while t (break))

;; Exit with a value
(while t (break 42))  ;; => 42

;; Find first match
(for x (list 10 20 30 40)
  (if (> x 25) (break x) nil))  ;; => 30

;; Nested loops — break exits only the innermost
(set sum 0)
(for i (list 1 2 3)
  (for j (list 10 20 30)
    (if (= j 20) (break nil)      ;; exits inner for
      (set sum (+ sum j)))))
sum  ;; => 30  (10 + 10 + 10)
```

`break` unwinds through `begin`, `let`, `if`, and any other intermediate
forms — it always targets the nearest loop boundary.

### Exceptions

The full design is in [STATE_EXEC_EXCEPTIONS.md](STATE_EXEC_EXCEPTIONS.md). An exception is an
instance of `Exception` or a class derived from it. `raise` raises one, `error` raises a
`RuntimeError`, and `try` catches them:

```lisp
(defclass VolumeError RuntimeError
  (init (self message volume)
    (super self init message)          ;; Exception's init sets message and data
    (set-attr self "volume" volume)
    self))

(try (raise (VolumeError "unreadable" "v1"))
  (catch (VolumeError e) (get-attr e "volume"))   ;; => "v1"
  (catch (e) (get-attr e "message"))              ;; any other exception
  (finally (print "done")))                       ;; however the try is left
```

- Catch clauses are tried in order; a clause matches an instance of its class or of a class
  derived from it. `(catch (Type) ...)` binds no variable, and `(catch (e) ...)` catches
  anything. A lone symbol is a class when it names one, otherwise the variable.
- The handler's variable is bound in a scope of its own: `set` in a handler binds there, so
  record effects in a list or dict (`append`, `set-attr`) when they should outlive it.
- `finally` runs when the body or a handler finishes, when an exception leaves the try, and when
  a `return` or `break` passes through. An exception, `return` or `break` in the cleanup replaces
  what was leaving.
- `(error message [data])` is `(raise (RuntimeError message data))`. `(isinstance x Class)`
  works for any class.
- `(assert cond [message [data]])` returns nil when `cond` is truthy. Otherwise it raises an
  `AssertionError` (derived from `Exception`, not `RuntimeError`) whose message is
  `assertion failed`, or `assertion failed: <message>` (a non-string message is printed), with
  `data` as its data. Its traceback ends at the `(assert ...)` form, so a host that reports an
  uncaught one (Ariadne's `failure_report`) shows the condition that failed:

  ```lisp
  (try (assert (= (+ 1 1) 3) "one and one")
    (catch (AssertionError e) (get-attr e "message")))  ;; => "assertion failed: one and one"
  (assert (> n 0) "n is positive")                       ;; uncaught:
  ;; AssertionError: assertion failed: n is positive (at (assert (> n 0) "n is positive"))
  ```

  Ariadne's `ari test` runs documents whose programs assert (docs/ARIADNE.md §13).

Every exception has `message`, `data`, `cause` (the exception being handled when it was raised),
`origin` (`"dsl"`, `"builtin"` or `"native"`) and `traceback` (the expressions being evaluated,
innermost last, at most 64). One from a native function also has `function`, and a C++ exception
of no mapped type is a `NativeError` with `native_type`.

The evaluator's and the builtins' errors are exceptions of these classes, so a program catches
them too: `NameError` (an undefined symbol), `TypeError` (a wrong type, a wrong number of
arguments, a malformed special form, calling a non-function), `ValueError`, `KeyError`,
`IndexError`, `ArithmeticError` (division by zero), `MemoryError` (a call over the allocation
limit), `ParseError`. A program can't catch a kill: a step, time or memory limit, `kill`, or an
evaluator's timeout or `interrupt()` ends it with no handler or `finally` run.

**The built-in classes are read-only.** There are 19 (`Exception`, `RuntimeError`, `TypeError`,
`ValueError`, `NameError`, `KeyError`, `IndexError`, `ArithmeticError`, `MemoryError`,
`ParseError`, `TimeoutError`, `NativeError`, `PythonError`, `WasmError`, `LockError`,
`DeadlockError`, `PermissionError`, `AssertionError`, `RecursionError`), and each class dict is one per OS process, shared by every
program in it. So no program may change one:

- `set-attr` and `del-attr` on one raise `TypeError`: `set-attr: built-in class is read-only:
  ValueError` (`del-attr: ...` likewise). That covers `ValueError.__cls_dict__`, a caught built-in
  exception's `__class__`, and its class's `__super__`.
- The C++ `set_field` refuses one the same way (`built-in class is read-only: ValueError`), so
  calling a class's `init` on its own class dict raises that `TypeError` too.
- A class derived from a built-in one has a dict of its own, which stays mutable, and
  `(defclass ValueError ...)` only rebinds the name in the program's environment.
- `(raise ValueError.__cls_dict__)` is still the `TypeError` `raise: expected an exception, got
  dict`: `raise` refuses anything that isn't an exception before it records where it was raised.
  A native function that throws a `dsl_exception` holding a built-in class dict has it raised as
  it is, with no traceback, cause or origin added to the shared dict.

A signal or watch handler's uncaught exception is raised in the program where the handler
interrupted it, so the program's own `try` can catch it.

**Raising from a native function.** Include `<cvc/state/state_exec/exceptions.h>`.
- `dsl_error(class_name, message)` raises a built-in class.
- `dsl_exception(value)` raises an exception value made with `make_exception`.
- Other C++ exceptions are mapped:

  | C++ exception | DSL class |
  |---|---|
  | `std::invalid_argument` | `ValueError` |
  | `std::out_of_range` | `IndexError` |
  | `std::bad_alloc` | `MemoryError` |
  | `parse_error` | `ParseError` |
  | a plain `std::runtime_error` | `RuntimeError` |
  | anything else | `NativeError` |

**When nothing catches it,** the process ends **`failed`**, which is not `killed`.
- **On a scheduler:**
  - `run()` doesn't throw it;
  - `get_exit_exception(pid)` returns the exception, and `get_exit_error(pid)` its
    `"Class: message"`;
  - `raise_exit_exception(pid)` throws it as a `dsl_exception`;
  - `process_info` carries both `exit_exception` and `exit_error`, and `scheduler_stats`
    counts `failed`.
- **On a bare evaluator:** `step()`, `run()` and `evaluate()` throw the `dsl_exception`.
- **The `dsl_exception`:** `what()` is `"Class: message"`, `value()` is the exception, and
  `class_chain()` names its classes. For an exception made from a C++ exception, `original()`
  is that exception.

**Raising into a state:** `stackless_evaluator::raise(state, exc)` raises an exception in a
state where it is evaluating.

**From Python:**
- A DSL exception that reaches Python raises `pycvc.dsl_error` (a `RuntimeError`). It has
  `.value`, `.dsl_class`, `.dsl_classes`, `.origin` and `.traceback`.
- Its type derives from `pycvc.dsl_class(name)` for each class in its chain, so
  `except pycvc.dsl_class("ValueError")` catches a `(defclass MyError ValueError)`.
- A registered Python function's exception is a `PythonError` in the DSL. Uncaught, it comes
  back to Python as the original exception, with the `dsl_error` as its `__cause__`.

---

## 3. Running Programs

### The Scheduler

The `scheduler` is the primary entry point.  It manages a collection of
processes, runs them cooperatively via time-slicing, and provides querying,
pausing, and resource-limit enforcement.

```cpp
#include <cvc/state/state_exec/scheduler.h>
using namespace cvc::state_exec;

// Choose a scheduling policy
scheduler sched(scheduling_policy::round_robin);   // default
scheduler sched2(scheduling_policy::priority);     // -20..19 nice values
scheduler sched3(scheduling_policy::priority_rr);  // priority + RR within tier
```

### Which Scheduler Runs a Program

There are two scheduler classes. Both step the stackless evaluator, one process step at a time,
on whichever thread calls them: `scheduler` holds a `stackless_evaluator`, and `async_scheduler`
an `async_stackless_evaluator`, which wraps one and steps it the same way.

- `scheduler` (synchronous): `(await)` returns at once, and an async function's kernel runs
  inline, so a process never parks on one.
- `async_scheduler`: a process parks on an async call or `(await)`, and resumes when the result
  comes back through the scheduler's ingress.

The recursive `evaluator` and `async_evaluator` run only where code builds one directly: tests,
`pycvc.evaluator`, and `state_exec_bench --executor recursive`. No scheduler uses them.

Which class each host and lane uses is fixed in code. No setting, command-line flag or
environment variable chooses it.

| Host or lane | Scheduler | Policy | Lock home |
|---|---|---|---|
| Ariadne actions (`on:`), residents (`on_tick`, `on_key`, `on_pointer`, `on_signal`) and the children they spawn; `AppRuntime`'s verbs; sliced tasks, net and stream intrinsics | the app's `async_scheduler`, `app::exec_scheduler()`, one for every document the app hosts, stepped by whichever thread calls `Runtime::drain` (or `app.exec_pump_frame()` between `drain_begin` and `drain_end`) | `state_exec.policy` | the app's manager; attached cross-thread when that manager is shared |
| The same, for a document `ariadne.exec.isolate_documents` isolates (`docs/ARIADNE.md` 2.5) | an `exec_group` of the document's own, registered as a frame group: pumped by the app's pool from `drain()` or `app.exec_pump_frame()`, on a worker or the calling thread for an `any` group (a lone one under `drain()` runs on its caller), on the calling thread for a `host` one | `state_exec.policy` | the app's manager, in the manager's own mode |
| Ariadne `init:` | a private `scheduler`, run to completion on the loading thread (at most 10 million steps and 5 s), with an inline async host of its own (`ictx.host`), which runs async calls in the step and charges them to the script's process | `round_robin` | the app's manager, same thread; never waits for a lock |
| Ariadne's read lane (`visible_when`, computed `bind:`, ...) | none: a long-lived `stackless_evaluator` (`ReactiveEngine`), during the render walk | - | - |
| pycvc `Exec(app)` | a private `async_scheduler` per `Exec`, stepped by whichever Python thread calls `run()` | its `policy` argument, else `state_exec.policy` | the app's manager, `threaded_host_attach()` |
| pycvc `ExecPool(app)`'s pooled `Exec`s | an `exec_group` each, pumped by the app's `exec_pool` on its workers and the thread calling `run_all` (fork-join); with `mode="continuous"`, attached for each batch and pumped by the workers whenever it has work (at `threads=0` by the `run_all` thread's `pump_host`) | `state_exec.policy` | the app's manager, in the manager's own mode |
| A program's `spawn-isolated` children, when its owner has a spawn set (an Ariadne document at `ariadne.exec.spawn_groups`, a pooled `Exec` at `ExecPool(spawn_groups=)`, a C++ host's `cvc::spawn_set`) | the set's `exec_group`s, driven as the host drives its own groups (frame groups, the host's `pump_all` list, or attached); without a set, the caller's own scheduler ([Isolated spawns](#isolated-spawns-spawn-isolated)) | `state_exec.policy` | the app's manager, in the manager's own mode |
| A host's `exec_group` | the group's own `async_scheduler`, pumped by `app.exec_pool().pump_all` (or `app.exec_pump_frame()` for a registered frame group) on the pool's workers and the calling thread, or by `exec_group::pump` on the host's thread; attached (`exec_pool::attach`), by the pool's workers whenever it has work, or by its attaching thread's `pump_host` ([Continuous mode](#continuous-mode)) | `state_exec.policy` | the app's manager, in the manager's own mode |
| `pycvc.scheduler(policy)`, `pycvc.async_scheduler(policy)`, or one built in C++ | the one built | the one passed (`round_robin` by default in C++) | private, unless given one with `set_lock_manager` |
| `cvc exec`, `cvc ps`, `cvc serve --enable-exec` (`exec_coordinator`) | a `scheduler` | `round_robin` | private |

**Threads.** Every scheduler is stepped by one thread at a time. Programs run in parallel where a
host steps several schedulers on threads of its own (several pycvc `Exec`s, each `run()` on its own
Python thread, or a C++ host that does the same), and where the app's pool pumps several groups at
once: pycvc's `ExecPool`, or a C++ host's own groups
([Execution Groups and the Pool](#execution-groups-and-the-pool)). Async functions' kernels and
threaded sliced-task chunks run on other threads too, and post their results back to the
scheduler. `state_exec.threads` sizes the app's pool, which those hosts use, and Ariadne's
isolated documents: a document may leave the frame thread only when the app tree also sets
`ariadne.exec.isolate_documents`, the document is eligible, and its group is `any`
(`docs/ARIADNE.md` 2.5). `ari` and `arigl` drive one document each, and arigl's documents always
stay on the frame thread. `state_exec.threads` also feeds the lock manager's `auto` mode ([Locks](#locks-with-lock),
"Single and shared mode").

**Nothing here changes while programs run.** Each choice is made when its object is built:

- `state_exec.policy` is read when `app::exec_scheduler()` is first built, and by each `Exec(app)`
  given no policy ([Priorities](#priorities)).
- `state_exec.locks.threading` and `state_exec.threads` are read when the app's lock manager is
  made; `state_exec.threads`, `state_exec.cpu_set` and `state_exec.deterministic` again when the
  app's pool is built (`app::exec_pool()`), unless the host gives `pool_options`.
- `state_exec.process_class` is read when `app::exec_scheduler()` is first built.

A host sets these on the app tree before anything calls `app::exec_scheduler()`,
`app::exec_async_host()` or `app::lock_manager()`. `ari` and `arigl` build the app scheduler while
they set up, before any document loads (`AppRuntime::register_quit`, `register_verb` and
`enable_net` each build it), and have no option that sets `state_exec.*`. A document cannot set
them either: its programs' writes are chrooted under its own prefix. So `ari` runs `round_robin`,
with a `single` lock manager unless pycvc is loaded in the same process.

What does change at run time: a process's priority (`set-priority`, `Exec.set_priority`,
`post_control`), the settings read on every submission (`state_exec.defaults.parser.*`,
`state_exec.defaults.data.*` and `state_exec.defaults.limits.*` on the async scheduler,
`ariadne.limits.*` and `ariadne.exec.lock_timeout`), and those each async scheduler reads when a
run loop starts after a change under `state_exec`: `state_exec.slice_steps`,
`state_exec.slice_seconds` ([Runs](#runs-several-steps-a-pick-slice_steps)) and
`state_exec.long_step_ms` ([The long-step monitor](#the-long-step-monitor)).

### Submitting Programs

```cpp
// From a string script
int pid = sched.execute(std::string("(+ 1 2)"));

// With options
execute_options opts;
opts.name        = "worker-1";
opts.uid         = "alice";
opts.gid         = "engineers";
opts.priority    = -5;      // higher priority (Unix nice style)
opts.max_steps   = 10000;   // kill after 10k evaluator steps
opts.max_time    = 5.0;     // kill after 5 seconds wall time
opts.max_memory  = 1048576; // 1 MB memory limit
opts.max_messages = 100;    // max 100 outbound messages
opts.on_complete = [](value_t result) {
    std::cout << "Done: " << to_string(result) << "\n";
};
int pid = sched.execute(std::string("(fib 20)"), opts);
```

Two options are threaded execution's Stage 3 (S3a). The async scheduler keeps both; the sync one
ignores both, since its processes never move:

- **`on_end`** (`std::function<void(const process &)>`) is called once when the process ends,
  finished, failed or killed, on the thread that ends it, after its locks are released (and before
  `on_complete`, for one that finished); and when a scheduler refuses the process: a spawn entry it
  refused (with a stand-in process, ended `killed` with the reason) or a moved process it killed on
  arrival. A throw from it is caught and ignored. Unlike `on_complete`, it does not keep a process
  from moving.
- **`rebind`** (`std::function<void(exec_group &)>`) makes the process movable: a move calls it on
  the target's thread with the target group ([Moving a process between
  groups](#moving-a-process-between-groups)). `fork` never copies it, and `restore` clears it.

### Running & Stepping

```cpp
// Run all processes to completion
auto results = sched.run();
// results is std::unordered_map<int, value_t>

// Run with a global step budget (partial execution)
auto results = sched.run(1000);        // at most 1000 total steps
auto results = sched.run(std::nullopt, 2.0);  // at most 2 seconds

// Single-step (one evaluator step for one process)
while (sched.has_runnable()) {
    sched.step();
}
```

### Checking Progress

```cpp
// Overall scheduler statistics
scheduler_stats stats = sched.get_stats();
// stats.total_processes, stats.running, stats.ready,
// stats.paused, stats.terminated, stats.killed, stats.total_steps

// List all processes
std::vector<process_info> procs = sched.list_processes();
for (auto& p : procs) {
    std::cout << p.pid << " " << p.name << " "
              << to_string(p.status) << " steps=" << p.step_count
              << " uid=" << p.uid << "\n";
}

// Query one process
auto info = sched.get_process_info(pid);
if (info) {
    std::cout << "Status: " << to_string(info->status) << "\n";
}

// Get result of a terminated process
auto result = sched.get_result(pid);
if (result) {
    std::cout << "Result: " << to_string(*result) << "\n";
}
```

### How the Schedulers Pick, Wait and Forget

Both schedulers keep their processes in a process table (`process_table.h`) with the indexes a
step needs, so no step scans, rebuilds or sorts the processes. (A step still gets dearer as the
processes grow from one to thousands, two to three times over, from cache misses on the process
it picks.)

- **The pick.** `round_robin` steps the runnable (ready or running) processes in pid order: the
  scheduler keeps an index, and each step takes the process at that index (modulo how many are
  runnable) and moves the index on. `priority` steps the lowest pid among the best (lowest)
  priority, however many are tied there (before the run queue the tie went to whatever an
  unstable `std::sort` left first, which was the lowest pid only while the runnable set fit the
  sort's insertion pass: 32 processes on MSVC, 16 on libstdc++); `priority_rr` goes round robin
  among the best priority's. Under a priority policy the run queue's level key is the process's
  effective priority (`process_table::level_key`), which is its base unless it inherits a better
  one through a lock ([Priorities](#priorities)); under `round_robin` every process is on one
  level. A process that becomes runnable takes its place by pid, so the order in which a set of
  processes interleaves is fixed by their pids, their statuses and their priorities, step by step.
  The run queue finds the pick without scanning (order statistics over the processes in pid
  order).
- **A pid below the newest** (threaded execution's S3a). `process_table::insert` appends, so it
  takes only a pid above every live one, which is what `execute`, `fork` and `restore` draw. A
  process that comes with a pid of its own (a spawn entry whose pid another thread drew, a process
  moved in from another group) goes into the async scheduler's table through
  `insert_ordered(p, &rr_index)`: at its pid's place among the live slots, the later slots
  renumbered and the order statistics rebuilt, O(n), and the round-robin index moved past it, so
  the next pick is the one it would have been. `detach(pid)` takes a live process out of every
  index and the table (a move's detach; the caller makes sure it waits for nothing). Neither runs
  until something posts a process or a move.
- **Sleeps and timed waits** wake from a timer heap, when their deadline comes; a message wakes
  the processes waiting on its channel from an index of waiters by channel.
- **The sync `run()` does not spin.** `max_steps` counts the run loop's iterations, the idle ones
  (nothing ready) included, and `max_time` the run's own time. While nothing is ready and
  processes sleep (or wait for a message with a time limit), `run()` used to spin through idle
  iterations until a deadline came or a budget ran out. It waits for the earliest deadline instead
  and charges the wait to both budgets as the spin spent them: to `max_time` as run time
  (`time_budget::charge_wait`), to `max_steps` at 100 ns an idle iteration, about what a spinning
  one took. So a host that pumps `run(N)` a frame gets control back at once when its N steps
  would run out before the next deadline (as the spin did, a few microseconds later), a bounded
  run to completion with steps to spare (Ariadne's init scripts: 10M steps, 5 s) waits for the
  sleeper, as the spin did, and a run whose `max_time` runs out first returns then. When only
  processes waiting for a message with no time limit are left, nothing in a synchronous run can
  wake them: `run()` returns at once when `max_steps` bounds it, else waits out `max_time`, else
  waits until `stop()`. A `post_control` from another thread (or a lock post) ends the wait, and
  `run()` applies it ([From another thread](#from-another-thread-stop-and-post_control)). An
  infinite (or huge) `max_time` or sleep is "never" (the time arithmetic saturates).
  `run_steps()` is `run()` without the map of results it returns: a host that reads
  only the results it needs (`get_result`) saves a map entry per finished process not yet reaped
  on every call (`async_scheduler::sync_run_steps()` likewise).
- **An idle host can wait for work.** `async_scheduler::wait_for_work(deadline)` blocks the
  scheduler's thread until a `post_message()` or a settled async call arrives (from any thread), a
  sleeper or timed wait is due, an async call's registration timeout passes, the next charge of a
  call whose process has a step or time limit is due (every millisecond while one runs: a kernel
  that never checks `cancelled()` is charged its run time as CPU time, and only a drain finds the
  limit reached, `docs/STATE_EXEC_EXCEPTIONS.md` 3.8), or the deadline passes; it returns at
  once when a process is ready. Only the calls of processes still running count: a call whose
  process ended without awaiting it (an abandoned future) runs on, but no drain times it out or
  charges it, so it doesn't end the wait either. Nor does a timeout that never passes (NaN or
  infinite). Processes parked until the next frame (`(await ...)`, `awaiting_frame_count()`) are
  the host's to wake with `wake_awaiting()`. pycvc's `Exec` waits this way instead of polling;
  while a coroutine is pending, its asyncio slice is the wait where asyncio's clock is fine (the
  slice blocks in the selector until its 5 ms stop timer), and a 5 ms beat follows a slice that
  returned at once (Windows before Python 3.13, whose ~15.6 ms clock runs that timer at once). A
  process with no limits is charged for a call at the drains the driver makes anyway (each
  settled call's final charge included), so a change to `limits.async_steps_per_cpu_ms` applies
  to the next of those.

  ```cpp
  for (;;) {
    sched.drain_ingress();
    sched.wake_awaiting();          // once per frame, if the host has frames
    if (sched.has_runnable())
      sched.sync_run(200000, 0.05);
    else
      sched.wait_for_work(std::chrono::steady_clock::now() + std::chrono::seconds(1));
  }
  ```
- **The async run's `max_steps` counts what its processes were charged**, not its picks. A
  pick's evaluator step is one, and what the step charged on top of it is counted too
  (`evaluation_stats::add_steps`): a scripting engine's slice (Ariadne's `ScriptSlice::charge`,
  a guest's fuel), an inline async call's run time (`docs/STATE_EXEC_EXCEPTIONS.md` 3.8). So work
  done inside a step can't stretch a pump past its budget, and `sync_run_steps()` returns the
  same count. A plain program charges one step a pick, as before. An iteration that picks nothing
  counts one.
- **Waits and the CPU.** A deadline of the timer heap, a sleeper's or a timed wait's (an
  `(await ...)` or a message wait with a time limit), is kept to well under a millisecond. On
  Windows, whose high-resolution timer fires on a ~0.5 ms grid, that costs up to ~0.6 ms of
  spinning at the end of each such wait (`detail::wakeup`): a run of millisecond sleeps still uses
  about half a core, against all of one while `run()` spun. Such a wait raises a thread at normal
  priority to above normal, so on a machine whose cores are all busy the thread gets one back
  when its timer fires rather than a scheduler quantum later; even so a blocked wait there can
  wake a few milliseconds late now and then, where the spin, which never gave its core up, did
  not. The thread is back at normal after the wait, unless its priority was changed meanwhile
  (that change stands), and a thread the host gave another priority keeps it: one lowered to keep
  the driver below the host's other threads isn't raised. Every other wait (a deadline of the
  caller's, a call's timeout or charge, a budget's end) may end up to ~0.5 ms late and burns no
  CPU. No wait ends before its time on the steady clock: when an OS timer fires early, the wait
  reads the clock and waits the rest, and a sleeper or a timed wait wakes only once the clock has
  reached its deadline. A call's timeout is waited for until the first clock tick at which the
  call counts as timed out (`async_call::timeout_point()`).
- **Finished processes** leave every index at once but stay in the table, so `get_result()`,
  `get_process_info()` and `get_results()` still report them, until `reap(pid)` erases one (both
  schedulers; a host that reaps from `on_complete` is fine: the process goes once its last step is
  over).
- **State watches** resolve their path under the root of the context that made them: a
  chrooted program's `state-watch` watches a node under its chroot. The scheduler's own watch
  root (`set_watch_root`), where it reads its settings, publishes them and, on the async
  scheduler, reads the rate it charges async calls at, is the host's, and `state-watch` never
  moves it for a chrooted context. An unchrooted context's `state-watch` sets it only on a
  scheduler that has none yet (`watch_root()` is null), which from then on reads its settings
  there, as before; since no host keeps that root alive, the scheduler holds it (and its
  ancestors) for as long as it is its watch root (`set_watch_root(root, pin)`). A scheduler class
  of a host's own (a `scheduler_base` outside this repo) overrides the 5-argument
  `register_watch_handler`, `watch_root()` and the 2-argument `set_watch_root`: the defaults drop
  a chrooted watch's root (its path then resolves under the scheduler's own watch root), report
  no watch root (so every unchrooted `state-watch` sets it again), and drop the pin. A watch is
  read only when something under its own root changed since the last poll: the scheduler counts
  each root's change signals while a watch resolves under it, so a quiet tree costs a step
  nothing however many watches there are, and a write reads only the watches whose root it is
  under: one under a document's chroot reads that document's watches (and those under the watch
  root above it), not another document's. `watch_polls()` counts the watch entries polled, one
  each time a watch is looked up, whether or not its node exists. This relies on writes firing
  the tree's signals, as `value()` writes do. Two kinds don't: `state::reset(..., fireCallbacks =
  false)`, and a node `operator()` creates. `state_list`'s `pop_back`, `erase`, `insert` and
  `clear` reset elements that way, but each then writes the list's size, which fires, so a watch
  on an element still sees it change (`WatchSeesAStateListElementPoppedOff`). A host that resets
  silently and writes nothing after it is seen at its next write that fires; the old every-step
  poll would have seen it at once. Likewise the async scheduler reads
  `limits.async_steps_per_cpu_ms` from the tree for its calls in flight only when the tree
  changed (and `set_id()` makes it read again), and a change still applies to the next charge.
  A drain reads it once, before it walks the calls in flight: a change of the rate is published
  (`effective.async_steps_per_cpu_ms`), a tree write whose slots run there and then and may kill
  or reap, so none runs while the calls are walked.
- **Settings.** What a submission reads from the tree (the async scheduler's
  `limits.max_alloc_bytes`, `limits.heap_check_steps`, `parser.*` and `data.*`) and the sync
  scheduler's inline-call rate are read again only when something under the tree's `state_exec`
  node changed (a count of that node's change signals, `detail::settings_changes`), so a
  submission doesn't walk the tree four times when nothing did, and writes elsewhere in the tree
  pay nothing for it. A change still applies to the next submission.
- **Time.** A step reads the steady clock once: within one `run()`, a step starts at the reading
  the step before it ended at, unless something other than picking it ran in between (a handler
  set up, a process finished, a watch poll, a cycle collection, an async-call charge, a sleeper's
  or timed wait's wake, connecting or disconnecting the watch count), and every time budget of
  the step uses that reading.

### Runs: Several Steps a Pick (`slice_steps`)

By default the async scheduler picks a process for every step. Threaded execution's Stage S
(STATE_EXEC_THREADED.md 4.4; built in `perf/threaded-ss`) lets one pick run several: a **run** is up
to `slice_steps` consecutive steps of one process, on one step's guards, clock reading and
accounting, with one drain, watch poll and pick per run instead of per step. A spike measured 46%
fewer ns/step at 256 than at 1 on `sched.single`. Only the run loop (`run()`, `sync_run()`,
`sync_run_steps()`, a group's pump) makes runs; `step()` and `sync_step()` are always one step. The
sync `scheduler` has no runs.

- **`slice_steps` 1, the default, is exactly the old loop.** The run loop takes the same
  `step_once` it always did, so behaviour, step counts and interleaving are today's.
- **Settings**, each winning over the next:
  - `async_scheduler::set_slice(steps, seconds = 1e-3)`, which is `set_slice_steps(steps)` and
    `set_slice_seconds(seconds)`; and `exec_group::options::slice_steps` and `slice_seconds`,
    which call the one they give. `steps` 0 means 1, and `seconds` 0 or less means 1 ms. Once one
    is called, the scheduler no longer reads that setting from the tree; the other still comes
    from it.
  - The tree's `state_exec.slice_steps` and `state_exec.slice_seconds`, under the scheduler's watch
    root, read when a run loop starts if something under `state_exec` changed. A value that is not
    a whole number above 0 (steps), or not a number read strictly (seconds: `"2ms"` is refused),
    leaves the one in force; seconds of 0 or less mean 1 ms, as in `set_slice`; a key missing
    (never set, or deleted) or empty gives the default below.
  - `CVC_EXEC_SLICE_STEPS`, read whenever a scheduler is made, so a test suite runs at 256
    unchanged.
  - Else 1, with `slice_seconds` 1 ms. `slice_steps()` and `slice_seconds()` read the values in
    force.
- **What ends a run** before `slice_steps`:
  - at any step: a park or other status change (`msg-recv`, `sleep`, a contended `with-lock`, a
    kill, a pause, the end); `max_steps` and the message limits, which stay exact; a post to the scheduler from another
    thread (`post_message`, `post_control`, a settled async call, a lock post), so a posted kill
    lands within one step; `stop()`; a reap; a process made ready at a better priority level than
    the runner's, or the runner's own level getting worse (a `set-priority`, a lock boost
    withdrawn), so the best level is run within one step (the `priority` policy's lowest-pid
    tie-break within a level is not kept); a pending signal or watch event;
  - at one clock reading after the run's steps 2, 4, 8 and 16, then every 16th step: past
    `slice_seconds`, only when the run loop has a time budget (on steps alone, runs end on steps
    only, and stay deterministic); the run loop's time budget, charged as the steps since its last
    check (`time_budget::spent(now, checks)`); the process's `max_time`; a due sleeper or timed
    wait; a due charge of an async call in flight (its timeout, or the 1 ms charge beat of a
    process with a step or time limit), not a call merely in flight.
  - A process with `max_step_time` (Ariadne's residents) or `max_memory` (Ariadne's actions)
    always runs one step a pick: the first keeps its per-step guard, the second its heap measured
    step by step.
- **Counting.** A run counts what its steps charged, as the run loop's `max_steps` does (a script
  engine's slice charges several), and never runs past what is left of that budget. CPU time is
  charged at the run's end, each step's cap scaled by the steps run, and the run's seconds are
  split over its steps' kinds (`evaluation_stats::step_time`) by count. `max_time` is checked at
  the 16-step readings, both halves (the run's CPU so far is read there while the process charges
  it): the deadline guard does not bound a run, since `step_now` checks no deadline between plain
  steps, only a native's long loop does.
- **What changes above 1:** the interleaving (each process's step count doesn't); watch events
  coalesce over a run (one event per watched node, with its value at the next poll); `max_time`
  overshoots by up to 16 steps; a sleeper at a better
  priority waits up to 16 steps. A test that asserts the order in which processes finish pins
  `slice_steps` 1, as `Groups.OC01` does.

**Four things are called a slice.** Only the last is a run:
- Ariadne's `ScriptSlice` (`script_engine.h`): one piece of a script engine's activation, done
  inside one scheduler step, within `ariadne.limits.<language>_slice_steps` (64) DSL steps, and
  charged to the process through `ScriptSlice::charge`.
- pycvc's `kSliceSteps` (`pycvc_exec.cpp`): the budget of each pump `Exec.run` and
  `ExecPool.run_all` make, 2000000 steps and 0.05 s (`kSliceSeconds`). One pump makes many picks.
- The bench's `drive_cfg::slice_steps` (`state_exec_bench.cpp`): the step budget of each pump the
  bench's driver makes between its checks (200000, with `slice_secs` 0.1 s on the async scheduler).
  `sched.single.*`'s `slice_steps` key is Stage S's.
- Stage S's `slice_steps`: the steps one pick may run of its process.

Sliced data work ([Sliced work](#sliced-work), `data.step_nodes`) is another thing again: deep-data
work split into data steps.

**How a slice ends** (`cvc/state/state_exec/activation.h`, W-1). Three things run a slice at a time,
and each reports the end in the same words, a `poll_result`:
- a pick on the async scheduler, for its process: `async_scheduler::last_poll()` and
  `last_poll_pid()`, read after `sync_step()` or a run;
- an engine's activation: `ScriptActivation::poll(slice)`, which is `step(slice)` and then
  `ScriptSlice::outcome()`;
- a guest's export call: `Call::poll(gas)` (`src/ariadne_wasm/guest_runtime.h`), whose `Call::State`
  is `poll_state`.

| `poll_state` | A pick's process | An engine's slice | A guest's call |
|---|---|---|---|
| `sliced` | ready or running: more to do | none of finish, yield, await or call | its gas ran out |
| `waiting` | waiting or paused | yield_frame, await or call | an async import is pending |
| `done` | terminated | finish | it returned |
| `trapped` | failed or killed | `step()` threw | it trapped |

A waiting end carries what it waits on (`poll_wait`): `frame` (a yield, `(await #f)`), `future`
(an engine's await), `call` (an engine's call), `message` (`msg-recv`), `timer` (`sleep`), `lock`
(`with-lock`), or `other`. `steps` is what the slice charged, in DSL steps: a pick's is what
`run()` counts for it, a run's whole length. A guest's poll counts gas instead, and the engine
converts at `wasm_gas_per_step`. Reporting changes nothing about how any of them runs: an Ariadne
lane still runs a DSL process a step a pick.

### Execution Groups and the Pool

Threaded execution's Stage 1a (STATE_EXEC_THREADED.md 4.1, 4.2, 4.9, 4.12) runs programs on
several threads through **execution groups**. A group (`exec_group`,
`<cvc/state/state_exec/exec_group.h>`) is one `async_scheduler` with its own async host (built on
first use), its own cycle registry and its own `math.random` stream, pumped by one thread at a
time. The app's **pool** (`app::exec_pool()`, `<cvc/core/exec_pool.h>`) pumps a set of groups at
once, fork-join: `pump_all(groups, budget, deadline)` pumps each group once, on persistent workers
and on the calling thread, and returns when all are done. Outside a `pump_all` no worker touches any
group, so host code (`get_process_info`, `get_result`, `reap`, `kill_owner`, `post_message`) runs
between pumps on the host's own thread, as it does on one scheduler today. A host can instead
attach its groups to the pool, which then pumps each whenever it has work, with no frame barrier
(S2a; [Continuous mode](#continuous-mode)).

```cpp
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exec_group.h>
namespace se = cvc::state_exec;

cvc::app app;
cvc::pool_options po;
po.threads = 4;                           // workers besides this thread; before anything makes
cvc::exec_pool &pool = app.exec_pool(po); // app.lock_manager(), so the manager is shared

std::vector<std::unique_ptr<se::exec_group>> owned;
std::vector<se::exec_group *> groups;
for (int i = 0; i < 8; ++i) {
  se::exec_group::options o;
  o.name = "job." + std::to_string(i);    // logs; the random seed in deterministic mode
  o.app = &app;                           // its policy, lock manager, pid source, kernel pool
  owned.push_back(std::make_unique<se::exec_group>(std::move(o)));
  groups.push_back(owned.back().get());
  groups.back()->execute(std::string("(begin (defun fib (n) (if (< n 2) n "
                                     "(+ (fib (- n 1)) (fib (- n 2))))) (fib 22))"));
}
const se::pump_budget budget{200000, 0.05}; // per group, per pump: steps and seconds
const auto busy = [&] {
  return std::any_of(groups.begin(), groups.end(),
                     [](se::exec_group *g) { return g->wants_pump(); });
};
while (busy())
  pool.pump_all(groups, budget, std::chrono::steady_clock::time_point::max());
// Between pumps, on this thread: read each group's results, reap, submit more.
```

- **What a group is built with.** The constructor builds its scheduler as `app::exec_scheduler()`
  builds the app's: the policy from `state_exec.policy`, the app's root as its watch root (or
  `options::watch_root`), the host parser and data defaults, the app's pid source (pids stay
  unique app-wide), and the app's lock manager in the manager's own mode. Its global env is
  `environment::extend(base)`: `options::base`, else `frozen_builtins(app)`, the app's one
  default environment, frozen, so a group builds no default environment of its own. A
  program's `set` binds in its own run env and never reaches the base. A base you share between
  groups must be frozen, since a `set` of a name bound in an unfrozen base writes it from
  whichever thread pumps the group; nothing checks it, and an unfrozen base one group owns is
  fine. Natives of your own go in an env over the base (below).
- **Affinity.** `group_affinity::any` (the default) may be pumped by any thread of the pool;
  `group_affinity::host` only by the `pump_all`'s caller, for a group whose natives or subscribers
  need the host thread.
- **Submitting.** `exec_group::execute(script, opts)`, or `execute(value_t, opts)`, which copies
  the value's lists and dicts first (a quoted literal is the AST's own node, so two groups, and
  your AST, never share one). A process submitted with no `owner` gets the group's
  `options::owner`, so `kill_owner(group.opts().owner)` reaches it. Submitting through
  `group.sched()` directly skips all three: no copy, no owner, and an `on_complete` that runs where
  the group is pumped.
- **Posting.** `group.sched().post_message(channel, value)` from any thread, as on one scheduler.
  A compound value you post is handed over: keep no reference to it, and never post one value to
  two groups (a data race in a release build; nothing checks it in Stage 1). It returns false when
  the ingress is full (S2b), and a key another group is the home of goes to that group ([Messages
  and control across groups](#messages-and-control-across-groups), where `channel_prefixes` and
  the pool's `post_message`, `post_control`, `kill_owner` and `info` are).
- **The frame.** A host with a frame loop registers its groups once
  (`app.register_frame_group(group)`, which returns a handle that unregisters on reset or
  destruction) and calls `app.exec_pump_frame()` each frame: one `pump_all` of every frame group
  with a 0.1 s deadline and Ariadne's budget, with the app scheduler pumped first on the calling
  thread, after any frame group the deadline skipped last frame, so a busy app scheduler cannot
  starve your groups (APP_API.md, "Program Execution").
- **Sizes and settings.** `threads` 0 (the default) pumps every group on the calling thread, in
  creation order. `pool_options::auto_threads` is the performance cores less one. Without
  `pool_options`, the pool takes `state_exec.threads`, `state_exec.cpu_set` and
  `state_exec.deterministic` from the tree when it is built; `CVC_EXEC_THREADS` overrides the
  tree's threads. Workers pump only when the app's lock manager is shared: if something made the
  manager single before the pool (an `exec_scheduler()` or `lock_manager()` call, or building a
  group, all of which make it), the pool runs inline and logs why. Every pool pumps a group whose
  lock home attached to a single manager on its caller only, whichever pool it is (logged once; a
  debug build asserts when a pool with workers is given one).
- **Destroying a group** takes its token (waiting for a pump in progress), closes its lock port,
  leaves the app's router (sending what it holds for other groups to their new homes, S2b), kills
  its processes, waits for its kernels, and reaps, then frees its scheduler and collects its
  registry (STATE_EXEC_THREADED.md 4.2). Destroy your groups before the app; never inside a
  `pump_all` that holds them, nor from a native or callback the pool runs (debug assertions). From
  inside the group's own pump (a native or an inline callback of its own process) it aborts, in
  every build.
- **Failures.** A C++ exception escaping a group's pump fails that group only: its processes are
  killed with the exit error "internal error", `failed()` is true, and the `pump_all` that pumped
  it returns it among its failed groups. No exception leaves a worker.

#### The pump scope

A program's objects go to its group's cycle registry, and `math.random` draws from its group's
stream, whichever thread pumps it. Both are in the group's scheduler's evaluation context
(`sched.evaluation_context()`, an `exec_context`), which its steps run in and which its natives
get as `call_args::context()`; a pump sets the group there, so a native reads its group as
`exec_group::current(args.context())`, and `group.pumping_here()` says whether the calling thread
pumps it. Nothing of it is kept per thread. The app's scheduler and each pycvc `Exec` have a
registry and a stream of their own too. Their tracked objects are read with
`tracked_objects(*sched.registry())` (or `group.registry()`) ([Reference
cycles](#reference-cycles)). A scheduler you build and give neither tracks into its evaluator's own
registry, collected and freed with it.

#### The pump owner

Each scheduler, sync or async, has a pump owner: the thread driving it. A driver holds
`pump_owner_scope` while it drives, and the rule is "no owner, or me": the scope takes an unset
owner, nests in a scope of its own thread, and throws `std::runtime_error` "scheduler: another
thread is pumping it" (`kPumpedElsewhereError`) when another thread holds it.
`pumped_elsewhere()` asks from any thread.

```cpp
{
  se::async_scheduler::pump_owner_scope owner(sched); // throws while another thread pumps it
  sched.drain_ingress();
  sched.wake_awaiting();
  sched.sync_run_steps(20000, 0.003);
}                                                     // released, with a release store
```

A group's pump holds its scheduler's owner as the group's token; pycvc's `Exec::run` holds its
`Exec`'s until it returns, and pycvc's raw pump calls for their call, so pycvc's raw scheduler
calls raise `RuntimeError` instead of racing a pump on another thread
(`bindings/pycvc/README.md`). Debug builds, and release builds run with `CVC_EXEC_VERIFY=1`, abort
when a scheduler's public mutator (`execute`, `kill`, `pause`, `reap`, `restore`, the priority
setters, ...) is called while another thread holds its owner. `post_message`, `post_control`,
`stop` and `is_running` stay callable from any thread.

#### Provider kinds and `exec_group::install`

A native that a group's process calls runs on the thread pumping the group, which in an `any`
group can be any worker. So a host registers each provider's natives with a kind,
`provider_affinity` (`<cvc/state/state_exec/intrinsics.h>`), and binds them into a group's env with
`exec_group::install(env, name, fn, kind)`:

| Kind | In a host-affinity group | In an `any` group |
|---|---|---|
| `provider_affinity::any` | bound as it is | bound as it is: it runs on whatever thread pumps the group, so it touches only its arguments, its own context, thread-safe tables, and the tree through pinned lookups |
| `provider_affinity::host_proxied` | bound as it is | bound as a wrapper: on a worker, the process parks, the body runs on the `pump_all`'s caller with copies of its arguments, and the process resumes with its value at the group's next pump; on the caller, at threads 0, or outside a `pump_all`, it runs inline |
| `provider_affinity::host_only` | bound as it is | not bound: a call is a `NameError`, never a race |

```cpp
se::exec_group &g = *groups[0];
se::environment_ptr env = se::environment::extend(se::frozen_builtins(app));
g.install(env, "score", score_fn, se::provider_affinity::any);          // pure, thread-safe
g.install(env, "log-line", log_fn, se::provider_affinity::host_proxied); // host state
g.install(env, "gl-upload", gl_fn, se::provider_affinity::host_only);    // GL context's thread
se::execute_options opts;
opts.env = se::environment::extend(env);  // the program's top-level definitions stay its own
g.execute(std::string("(begin (log-line \"start\") (score 42))"), opts);
```

When in doubt, a native is `host_only` (or the group `group_affinity::host`). libcvc's builtins,
stdlib and intrinsics are `any`, and so are pycvc's Python natives, which take the GIL themselves.
A spawned child inherits its parent's context, so its natives are the same (`make_spawn_context`
copies the context's `sched` and `host` too).

#### Ariadne providers

An Ariadne host gives the documents' programs natives of its own through providers
(`<cvc/ariadne/ariadne.h>`), functions that run each time a program's env is built and bind
natives into it. Each is registered with its kind, once, at setup, before the first document
loads (or before its first frame: one registered once a document's programs run binds in its
isolated `any` group, if it is `host_only`, the first time nothing of the document runs, at the
latest at its next load; [Late registrations](#late-registrations)):

```cpp
namespace ari = cvc::ariadne;
namespace se = cvc::state_exec;
ari::register_action_intrinsics(
    app,
    [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
      // An async function on the calling program's host: its group's in an isolated document.
      se::register_async_fn(env, *ictx.host, "nav-step",
                            [&app](std::span<const se::value_t>) -> se::async_kernel {
                              return [&app](se::async_call &) -> se::value_t {
                                return se::value_t(step_nav(app)); // a fresh string
                              };
                            });
    },
    se::provider_affinity::any);
```

Without a kind, `register_action_intrinsics(app, provider)` registers it `host_only`. In the app
scheduler, in the `init:` lane and in a document group pumped on the host thread, every provider
runs as it is. In an isolated document's `any` group, which a worker may pump
(`docs/ARIADNE.md` 2.5), each runs by its kind:

| Kind | In an `any` document group | Choose it for |
|---|---|---|
| `any` | runs as it is; its natives run on whatever thread pumps the group | natives that touch only their arguments, their context, thread-safe tables and the tree through pinned lookups; async functions on `*ictx.host`, whose marshal touches nothing and whose kernel runs on the app's kernel pools ([The kernel pools](#the-kernel-pools)) (libcvc's net and stream verbs, `AppRuntime::register_async_verb`) |
| `host_proxied` | runs into a scratch scope over the env; each native it binds there is installed through `exec_group::install(..., host_proxied)`, so on a worker its process parks and the native runs on the frame's thread after the group's pump, the program resuming a frame later; anything else it bound is bound as it is | synchronous natives over host state one thread may touch: a UI side effect (`open-url`), raw tree walks (`data-*`, the room verbs), process-global sessions (oidc) |
| `host_only` | does not run: its names are `NameError`s there, and `has?` does not see them; a document whose env would hold one gets a `host` group instead, pumped on the frame's thread | natives that need the host thread itself (GL, SDL's devices, a callback holding a lock or the GIL), and any nobody has audited (`AppRuntime::register_verb`, `register_function`, `register_async_function`) |

Rules for a provider that is not `host_only`:
- **Its body is thread-safe.** A spawned child's env is built on the thread pumping its group,
  a worker in an `any` group, so the body reads only its context, immutable or atomic state it
  captured, or state behind a lock, and binds into the new env. `AppRuntime`'s bodies copy its verb
  table under a process-wide lock, then bind unlocked.
- **A `host_proxied` provider binds synchronous natives only.** An async function, wrapped, would
  run its kernel inline on the frame's thread, where its host has no running process, uncharged.
- **Anything it binds that is not a native is fresh for each env, or immutable.** It goes into an
  `any` group's env as it is, and two groups' programs must never share a mutable value.
- **An `any` native that documents share serializes what must stay whole.** Two documents on two
  workers can call it at once on one shared object: libcvc's `ws-send` holds its connection's send
  lock across a whole frame, since libcurl would continue a partly sent frame with the other
  thread's bytes.
- **A blocking kernel stops when its call is cancelled.** A kill or the host's shutdown cancels
  the call, and an isolated document's teardown waits for its group's kernels, so a kernel that
  blocks checks `call.cancel_requested()` (or `call.cancelled()`) and ends soon after. One that
  makes http requests passes that check as the request's `HttpRequest::cancelled` (to `resolve`
  as its `UriCancelled`, to a credential's `renew` as its `cancelled`): the transfer is then
  aborted within about a second, with the reply "cvc::net: cancelled", as net's `http_kernel` and
  `uri_fetch_kernel` do (the browser's fetch ignores it). The check is an argument, never a
  `thread_local`: libcvc keeps no process-wide state (VOLROVER-LIBRARY-PORTS-ROADMAP.md 1.3).
- **A stream it opens with the program's scheduler is owned by the document.** Hand it to the
  document's stream table (`own_document_stream`, as `room-subscribe` does; `stream-open` does it
  itself), so the document re-points it when it moves (`retarget_document_streams`) and closes it
  when it goes. A stream that is the host's opens on group 0 (`stream_params::scheduler` null).

**Subscribers.** A host that connects a state subscriber that must run on the host thread (a
renderer's camera, a HUD) where documents write declares its prefix before `load()`:
`AppRuntime::declare_thread_affine_prefix(prefix)`. An isolated document gets a `host` group when a
declared prefix is at, above or under its own: a write emits `childChanged` on the written node's
parent and on every ancestor, on the writing thread, so a subscriber above the document hears its
writes too. `AriRuntime` declares its scene prefix. STATE_EXEC_THREADED.md 4.8 lists the library's
subscribers and which are safe off the host thread.

**Posting to the caller's group.** A provider whose natives post a message for the calling program
(a done channel, a stream's events, progress) posts it to the scheduler the program's host parks
on, read when the env is built, never to `app.exec_scheduler()` directly:

```cpp
se::async_scheduler *const parks = ictx.host->parking_scheduler(); // the program's group
const auto post = [&app, parks](const std::string &chan, const se::value_t &v) {
  (parks ? *parks : app.exec_scheduler()).post_message(chan, v); // null: the init: lane
};
```

`parking_scheduler()` is null only for an inline host (the `init:` lane's, whose posts then go to
the app scheduler, where the document's programs are when they are not isolated). A post to
`app.exec_scheduler()` on a channel of an isolated document's program (a key under its prefix) is
routed to the document's group, the key's home, by the app's router (threaded execution's S2b,
[Messages and control across groups](#messages-and-control-across-groups)): it arrives, one hop
later than a post to the parking scheduler, which stays the better choice. A `#` key is never
routed, so a post on one to `app.exec_scheduler()` stays in group 0's queue and never wakes an
isolated document's program. The captured scheduler lives while the document stays in its group: a
move or teardown destroys the group once its host's own calls (async functions on `*ictx.host`) have
ended, which do not include work the host does not track, such as an `app::compute_async` job. Such
a job must end before the document moves or goes; work that answers a program is simpler as an async
function on `*ictx.host` (`register_async_fn`), as `nav_compute` does. Resolve the channel in the
provider's body, on the env's thread (`resolve_channel_key(ictx.root_path, name)`), never in a
kernel. `AppRuntime`'s done channels and libcvc's streams (`stream_params::scheduler`) work this
way; a stream posts there from its producer thread too, and a stream the document owns follows it
when it moves (its member `stream::retarget(from, to)`, through `retarget_document_streams`).

**Work that answers by itself** (an `async_work` whose `start` hands the call to a transport that
settles it on a thread of its own) keeps the host's finisher, `ictx.host->make_finisher()`, not
the host: an isolated document's group, and its host, go with the document, and a transport may
answer just then. `finisher::finish(call)` posts the settled call's outcome under the host's lock,
and only while the host has not begun to shut down (it returns false then, and the shutdown has
cancelled the call). Check `call->cancel_requested()` before settling, so a cancelled call keeps
the outcome its cancel gave it. The host's shutdown runs the calls' `on_cancel` hooks outside that
lock, so a hook may wait for the transport's thread even while that thread is in
`finisher::finish`. Net's started requests do this.

#### Late registrations

A provider (`register_action_intrinsics`) or an `AppRuntime` verb or function registered after a
document was placed makes its placement stale. It is decided again the first time nothing of the
document runs (no live action, started resident or mount tick, nor spawned child), so the move
kills nothing, and at the latest at its next restart (a load, `set_root` or a lane's program). A
registration between `load()` and the first frame therefore still moves an isolated document to a
`host` group when it adds a `host_only` name, and binds it, and so does one into a document with no
resident, child or action left, at its next idle frame. While something of it runs, a late
`host_only` name is a `NameError` in its `any` group, and the app's log says once that "it binds
once nothing of the document runs, or at its next load (until then a host_only one is a NameError
in its isolated group)". In group 0 and a `host` group every
kind is bound as it is, so a late name binds in the next env built there, and a late `any` or
`host_proxied` provider binds in an `any` group too (`docs/ARIADNE.md` 2.5).

#### The host-call queue

A `host_proxied` body called on a worker goes onto the host-call queue of the `pump_all` pumping
its group (`exec_pool::run_on_host`). That call's caller runs its queue while it waits at the join,
and `pump_all` returns only with its queue empty. The rules that keep it deadlock-free:

- A body called by the caller itself, or with no `pump_all` pumping its group (threads 0
  included), runs inline: the caller never waits for itself.
- The caller runs a parked process's body once its group's pump has ended, with the group's
  registry and random stream bound; the process resumes at the group's next pump.
- At a point that cannot park (a generator body), the worker blocks until the caller has run the
  body; the caller runs such a body as soon as it services its queue, so it always gets there.
- A body, and an `on_complete` callback the pool runs, must not call `pump_all` or destroy a group
  (debug assertions).
- A group's teardown drops its queued bodies unrun (its kills have cancelled their calls).
- Each `pump_all` has its own queue, serviced only by its caller: "the host thread" is the caller
  of the body's `pump_all`. With two threads calling `pump_all` at once, the bodies of one provider
  can run on both at once, so a provider whose state only one thread may touch serializes its
  bodies itself.
- An attached group has no `pump_all`: its bodies go onto its attaching thread's queue instead
  ([Continuous mode](#continuous-mode)).

#### `on_complete` in groups the pool pumps

In a threaded `pump_all` (a pool with workers, not deterministic), an `execute_options::on_complete`
given through `exec_group::execute` does not run in the pump, whichever thread pumps its group, a
worker or the caller: it is queued, and the `pump_all`'s caller runs it after the join, group by
group in the order their pumps ended, each group's in completion order, with the group's registry
and random stream bound. If one throws, the rest still run and `pump_all` rethrows the first. At
threads 0 and in deterministic mode the callbacks run inline in the pump, as a scheduler always
has. A callback given to `group.sched().execute` instead runs where the group is pumped, inside
the pump, on a worker included. The values a callback gets belong to the group, so drop them before
the next pump. A host that wants completion without a callback reads `get_process_info` after each
`pump_all`, as the bench's `mt.groups` does. An attached group's callbacks run on its attaching
thread's host queue instead ([Continuous mode](#continuous-mode)).

#### Continuous mode

`pump_all` pumps groups when the host asks, a frame at a time. A host that wants its groups pumped
whenever they have work (a server, a headless simulation) attaches them instead (threaded
execution's S2a; STATE_EXEC_THREADED.md 4.4, 4.9, 4.12; APP_API.md, "Continuous mode", has the
loop): `pool.attach(group)`, on the thread that will drive them, the group's **attaching thread**.
Ariadne stays fork-join, and so does pycvc's `ExecPool` by default;
`ExecPool(..., mode="continuous")` attaches its pooled groups for each batch, its `run_all` thread
their attaching thread ([`ExecPool` or several `Exec`s](#execpool-or-several-execs)).

**What runs where.**
- The group's processes run on the pool's workers, a pump at a time on the pool's budget
  (`pool_options::pump_steps`, 20000 steps, and `pump_seconds`, 2 ms), whenever a post (a message,
  a completed async call, a lock grant, a control) or a timer it published wakes it; an idle group
  takes no thread. A `group_affinity::host` group, a group on a single lock manager, and every
  group of a pool with no workers or in deterministic mode are pumped by the attaching thread
  alone, in `pump_host` (deterministic mode: one pass in creation order a call, the frames counted
  by the calls, so a run repeats).
- Its natives run where it is pumped, as in fork-join.
- Its `host_proxied` bodies and `on_complete` callbacks run on the attaching thread, from its host
  queue, under the group's token with the group's registry and stream bound, in that thread's
  `pump_host`, `wait_for_work`, `with_group` and `detach`, or inline when the attaching thread
  pumps the group itself. One group's bodies run in the order queued, except a waiting body (a
  call that cannot park), which runs at once under its blocked worker's token.
- A C++ exception escaping a pump fails the group: its processes are killed with "internal error"
  where it was pumped, and `take_failed()` on the attaching thread returns it once, detached.

**The token.** A worker may pump an attached group at any moment, so the host touches its
scheduler only inside `pool.with_group(group, fn)`: to submit, read process info or results, kill
or reap. `fn` runs on the calling thread once a pump in progress has ended, workers stay off the
group while it runs, and the group is woken after it, since a submit or a kill made under the
token posts nothing. `group.execute(...)` from outside `with_group` takes it by itself;
`group.sched()`'s mutators do not (debug builds and `CVC_EXEC_VERIFY=1` abort on one called while
a worker pumps: [The pump owner](#the-pump-owner)). Posts (`post_message`, `post_control`) need no
token, and wake the group.

**The host loop.** The attaching thread never blocks without servicing its host queue: a worker
whose process waits for a host body is stuck until the thread runs it (each wait over 10 ms is
counted in `pool_stats::long_host_waits` and logged, once a group a minute). So it keeps calling
`pool.pump_host(budget)`, else `pool.wait_for_work(timeout)`, and `pool.take_failed()` each turn (a
failed group counts as work for `wait_for_work` until it is taken). `pump_host` and
`wait_for_work` rethrow the first exception a body or callback threw. Work elsewhere on that
thread (rendering, computing) freezes no group: the workers go on pumping it, and only its waiting
bodies wait.

**Detaching.** `pool.detach(group)`, on the attaching thread, waits for a pump in progress
(servicing the queue), runs the group's queued bodies and callbacks, and leaves an ordinary group,
which `pump_all` takes again. Destroying an attached group, on its attaching thread, detaches it
first, then kills; its queued entries are dropped unrun, since the kills cancel their calls.
Detach everything before the attaching thread exits: nothing checks it, and `~exec_pool` asserts
that nothing is attached.

**Refusals and aborts.**
- `attach` throws `std::logic_error` for a group attached already (to any pool), one a `pump_all`
  holds, or one whose scheduler has a wake notifier installed (`ExecPool.run_all` installs one for
  its batch); `pump_all` refuses an attached group (an assertion; `std::logic_error` in release
  builds).
- `detach` throws `std::logic_error` from inside the group's own pump (a native or an inline
  callback of a group the attaching thread pumps) or its own waiting body, and `with_group` does
  inside the group's own waiting body: each would wait for itself. `with_group` inside the group's
  own pump or `with_group` nests.
- Destroying a group inside its own `with_group`, host body or waiting body aborts in every build,
  as inside its own pump.

#### The long-step monitor

A step that holds a worker for long stalls its group, and in fork-join mode its frame. The
long-step monitor (S2a; STATE_EXEC_THREADED.md 4.9) counts each step longer than a threshold, one
that throws included, and logs it with the name of the native it ended in, at most once per name
per minute, through the app at level 2:

```
long step: http-get took 12.4 ms (group 'docs.d1')
```

- The name is the call site's head symbol (`+`, `f` in `(f x)`), `native` for a function a
  deep-data job called (`collections.map`'s callback), `with-lock` for a lock wait, `super`, or
  `(no native)` when the step applied none.
- The threshold is the tree's `state_exec.long_step_ms` (milliseconds, a number read strictly,
  under the scheduler's watch root, when a run loop starts after a change under `state_exec`; 0 or
  less turns it off), else 1 ms for every group a pool with workers pumps (fork-join or
  continuous), else off. Group 0 logs `(group 0)`. Off, it reads no clock.
- At `slice_steps` above 1 it times a run's windows between its clock readings (steps 2, 4, 8, 16,
  then every 16th) and names each window's last step's native.
- From C++, `async_scheduler::long_steps()` counts the caught steps, `set_long_step_sink(fn)`
  replaces where they go and `set_long_step_default(seconds)` the default, on the pump owner's
  thread.
- The time is wall time: on a loaded machine the OS's preemption can make any step long at 1 ms.

#### The kernel pools

Async functions' kernels (`executor::background()`, the default) run on the app's kernel pools.
While the app's exec pool has no workers, that is one pool, the background pool, as it always was.
Once `app.exec_pool()` is built with workers, they split (STATE_EXEC_THREADED.md 4.9; APP_API.md,
"The kernel pools"):
- the kernel of an I/O call (`async_options::io`: it waits on something outside the program, as the
  net and room calls do) stays on the background pool, `background_io` then, at its size;
- any other runs on `background_cpu`, max(1, cores - exec workers) workers of its own, so CPU-bound
  kernels and exec workers fill the cores without oversubscribing them.

So a kernel that blocks (a transfer, a long file read) is registered with `io` set, which also
charges its call its one step and no run time or CPU (`docs/STATE_EXEC_EXCEPTIONS.md` 3.8); else
it holds a `background_cpu` worker the CPU-bound kernels need. `setThreadPoolSize` then sizes
`background_io` only.

#### Messages and control across groups

Threaded execution's S2b (STATE_EXEC_THREADED.md 4.5, 4.6; the rules are in the header comment of
`<cvc/state/state_exec/exec_router.h>`) lets the groups of one app exchange messages and control
each other's processes, through the app's router (`app.exec_router()`).

**Homes.** Every resolved channel key has one home group: the group that registered the longest
prefix covering it (`exec_group::options::channel_prefixes`, registered when the group is built,
unregistered when it goes), else group 0, the app scheduler. Ariadne registers an isolated
document's prefix, and pycvc's `ExecPool` each pooled `Exec`'s chroot. A key with a `#` (the
runtime's tick, key, pointer and future channels) is never routed: it stays in the group that
resolves it. A group with no prefix (a host's own group, as before S2b) keeps every key no other
group's prefix covers in its own scheduler; only a key under another group's prefix leaves it. So
two prefix-less groups never meet on a key: give one a prefix.

```cpp
se::exec_group::options o;
o.name = "sim";
o.app = &app;
o.channel_prefixes = {"sim"};          // "sim" and "sim.*" are homed here, from any group
se::exec_group sim(std::move(o));
```

**When it is on.** While a group other than group 0 has a prefix (or a wait recorded across
groups is outstanding), a program's `msg-send` on a key homed elsewhere is posted to the home,
which delivers it at its next drain, to its waiters or into its pending FIFO, and a `msg-recv`
parks the process and subscribes at the home. With no prefix registered a scheduler never asks the
router anything: one group costs what it did. Order is kept per sending group and channel, not
across groups; a message that came back from a waiter that had stopped waiting may be handed out
after later ones; nothing is lost or delivered twice. `msg-pending` on a key homed elsewhere gives
the count the home last published, at the end of its last run loop (threaded execution's S2c), so
it is at most one of the home's pumps stale, and 0 once that home is being torn down. A `#` key is
never homed elsewhere.

**Group 0 holds the app-global keys** (`/x`, and every key no prefix covers), so a host that pumps
group 0 only while it has live processes would strand a message routed there: pump it while
`has_pending_ingress()` is true too, as `exec_pump_frame`, Ariadne's drain and `ExecPool.run_all`
do, taking its token in a try (`pump_owner_scope`, which throws while another thread holds it).

**Host posts.** `group.sched().post_message(key, value)` and `app.exec_scheduler().post_message`
forward a key homed in another group to its home, and `pool.post_message(key, value)` posts to the
home directly; a post to the scheduler the program parks on stays one hop shorter. Each returns
false when the home refused the post: its ingress holds `state_exec.groups.ingress_cap` posts and
sends not yet drained (65536 by default, 0 for none). A program's `msg-send` refused so returns
`{status "error", path, reason "ingress full"}` (section 6).

**Control.** `pool.post_control(pid, cmd)` posts a host's command to the group `pid` is in (the
app's pid directory has every pid from its creation to its reap), true once that group took it.
`pool.kill_owner(owner)` kills an owner's processes in every group and returns once each group has
done it (never from inside a pump of the pool, nor from a `done` or `on_end` that a `kill_owner`'s
or `move`'s wait runs in its drain of an unattached group). `pool.info(pid)` reads the row the
process's group last published at the end of a run loop. `pool.move(pid, group)` and
`pool.post_move` move a process to another group of its spawn set ([Moving a process between
groups](#moving-a-process-between-groups)). From programs, the owner rule applies (section 4,
"Process Lifecycle"): a process with an owner reaches only its owner's processes, locally and in
other groups, and owner `""` reaches nothing in another group.

**Teardown.** A group's destructor sends what it holds for other groups (pending messages of its
keys, waits recorded there, broadcasts in flight, queued router entries) to each key's new home
before its prefixes go, so destroying a group loses no message another group sent it; the
messages of keys it did not home (`#` keys, a prefix-less group's own) die with it, counted in
`ingress_counters().destroy_dropped`. `ingress_counters()` (any thread) also counts refusals at
the cap, requeues, stale copies dropped, a full FIFO's drops, refused commands and a drain's
throws (STATE_EXEC_THREADED.md 4.17).

**Gaps** (documented): when a prefix's group goes, its keys are each prefix-less group's own again,
so those groups stop meeting on them; and registering a prefix moves nothing already parked, so
messages and waits left in group 0 for a key that a new group then homes stay there.

#### Moving a process between groups

Threaded execution's S3a (STATE_EXEC_THREADED.md 4.3, 4.7, 4.15; the rules are in the comment
above `class async_scheduler` in `<cvc/state/state_exec/async_scheduler.h>`) moves a live process
from one group's scheduler to another's, with its pid, its state and everything it holds. S3b's
`spawn-isolated` makes movable processes (a spawn set's children whose spawn context says so,
[Isolated spawns](#isolated-spawns-spawn-isolated)), and S3c moves them through the pool
(`<cvc/core/exec_pool.h>`; STATE_EXEC_THREADED.md 4.15):

```cpp
cvc::exec_pool &pool = app.exec_pool();
// kids is the owner's cvc::spawn_set; pid one of its children, now in kids.groups()[0].
bool moved = pool.move(pid, *kids.groups()[1]);   // waits; true once the adopt is posted
pool.post_move(pid, *kids.groups()[0],            // no wait, any thread
               [](bool moved) { /* the drain that applies or refuses it */ });
```

- **`pool.move(pid, to)`** posts the move control below to the group the app's directory has
  `pid` in and waits for its verdict, getting that group pumped as `kill_owner` does (drained on
  this thread when it may be, else waited for while this thread services its host queue), so it
  returns for every drive of a set and at threads 0. True means the adopt was posted to `to`.
  False, with nothing posted, for a pid in no group or in group 0, a pool with no app, and a `to`
  outside the process's spawn set or equal to its group (the target rule: the owner, its key homes
  and its teardown stay the set's); false after the post when the source refused the move
  (`can_move`, the walk, a closed target; counted in its `move_counters().moves_refused`) or was
  torn down. Each try of the wait reads the directory again: while the pid has gone on to a live
  group the wait goes on there (the control is forwarded to it), and it ends with false when the
  group the directory names (the source, or where the pid went on to) is a failed attached group
  (its pump threw; `take_failed`), or the source has failed and the directory names none. It
  throws `std::logic_error` from inside a pump, a host body or a callback of the pool, the
  source's own pump, or a `done` or `on_end` that the wait of a `kill_owner` or `move` runs in
  its drain of an unattached group, before posting anything. A source attached to a thread that
  never pumps it again keeps it waiting, as `kill_owner`.
- **`pool.post_move(pid, to, done)`** posts the same control and returns at once: true when the
  source took it, then `done` is called once with the verdict, by the group that applies or
  refuses the control (the source, or the group its moved-to map forwards it to), or with false
  by a destructor. False, `done` never called, for what `move` refuses before posting, and for a
  post refused on the way (the handle's forward walk, `group_ref::post_control`: the source, or a
  group the pid went on to, torn down). Any thread, inside pool work too.
- **Forced moves** (`pool_options::force_process_move` or `CVC_EXEC_FORCE_PROCESS_MOVE=1`, a test
  aid): every 10th pump of a spawn group whose set has two or more groups moves its movable ready
  processes to the next group of the set, round robin, counted in `pool_stats::forced_moves`. It is
  apart from `force_move` (`CVC_EXEC_FORCE_MOVE=1`), which gives each pump to another thread and
  moves no process; either runs without the other. A move adds no step to the moved process and
  leaves it as it was. Two forced runs in deterministic mode agree with each other; at threads 0
  outside it they agree but for `math.random`'s draws, whose streams are then seeded from
  `std::random_device` (unless a group is given a seed), forced or not. No test suite asserts
  anything that depends on the schedule, so each passes under it with the same results. But a forced
  run can differ from an unforced one wherever a result does depend on the schedule:
  - `math.random` draws from the stream of the group that runs the call, seeded from the group's
    name in deterministic mode, so a moved process, and every process sharing either group's
    stream, draws other numbers;
  - a move changes the schedule, so what can differ between pool sizes can differ here: the
    arrival order across senders, a lock wait's steps (a section that waits takes 2 more steps)
    and where a host-timed signal lands.
- **Lock holders move** (since S3c): their lock records go with them, rekeyed to the target's lock
  home inside the post (STATE_EXEC_LOCKS.md 9.3). A process waiting for a lock does not move.

A C++ host can also post the move control itself, as the move core's tests do, of such a child or
of a process it made movable itself (between groups the pool's target rule does not check):

```cpp
// The process, made movable. Its context (ictx, the intrinsics_context its natives were registered
// against) is its own, held only by the process; its env is its own scope over a frozen base.
// rebind runs on the target's thread when the process arrives.
se::execute_options o;
o.env = se::environment::extend(frozen_base);
o.keep_alive = ictx;                   // std::shared_ptr<se::intrinsics_context>
o.rebind = [raw = ictx.get()](se::exec_group &to) {
  raw->sched = &to.sched();            // and its host and tracker, if its natives use them
};
int pid = a.execute(script, o);
o = {};                                // nothing but the process may hold its env
ictx.reset();                          // nor its context

// The move: applied in a's next drain, between steps; adopted in b's.
se::control_cmd cmd;
cmd.what = se::control_cmd::kind::move;
cmd.move = std::make_shared<se::move_order>();
cmd.move->to = &b;
cmd.move->to_handle = b.route();
cmd.move->on_adopt = [](int pid, bool adopted) { /* b's thread: false if killed on arrival */ };
cmd.done = [](bool moved) { /* a's thread: true once the adopt is posted */ };
a.sched().post_control(pid, std::move(cmd));
```

**What happens.** The source applies the control in its drain: `can_move`, the isolation walk,
then the detach, which takes the process out of its table and posts it to the target's ordered
ingress. A posted process is the ingress's fourth kind of entry, after messages, commands and
router entries, and the pid's directory entry moves to the target inside the same post. The
target adopts it at its next drain: at its pid's place in its run queue, its tracked objects in
its registry, then its `rebind`. It keeps its pid, state, inbox, signal handlers, pending signals
and budgets, and the move costs it no step. `done(true)` means the adopt was posted, not applied
(the target may already have applied it); `on_adopt` says how it ended. Pid -1 moves every movable
ready process of the source.

**Commands follow the process, in order.** One poster's commands for one pid are applied in the
order it posted them, across a move. Commands still queued at the source for the pid go with the
adopt, behind it (a drain puts what follows a `move` command back in the queue before applying it,
then takes back what is left of it). A command posted to the source after the move finds the pid
among the last 4096 it moved and is posted on to the target by the posting thread
(`async_scheduler::post_control`; `pool.post_control` walks from group to group the same way), so
one posted with the directory's answer from before the move still lands. If the target has closed
meanwhile, the scheduler's `post_control` calls the `done` with false and returns false, and the
pool's returns false without calling it, as for any group gone. `pool.info(pid)` finds a process
in mid-move too: the target answers with the row the source built until it publishes its own.
`move_counters()` (any thread) counts moves, refused moves, adopts, adopts killed, spawn entries
made and refused, and commands sent on.

**What refuses a move.** `sched.can_move(pid)` (the scheduler's thread) says why a process can't
move now, as a `move_refusal` that `to_string` names: `unknown`, `reap_marked`, `current`,
`not_ready` (parked, paused, running or ended), `data_work` (a heap measurement included),
`reading`, `async_call`, `watches`, `fork_family`, `lock_wait`, `holder` (only before S3c, which
moves lock holders), `on_complete`, `not_movable`, `shared_account` or `owner_closing`. Each is a
public single check too (`check_status`, `check_locks`, ...). The move itself adds
`other_manager`, `shared` (the walk refused) and `target_closed`. A refused move leaves the process
where it was; its `done` gets false when nothing moved.

**The isolation walk** (`check_isolated(members, options, &census)`, `heap.h`) takes processes of
one scheduler, on the thread holding its token, between steps. In `counts` mode (a move's) it
refuses anything the members reach that something outside them holds: every list, dict, unfrozen
environment, closure and generator must have exactly as many owners as the members' references to
it. In `reach` mode (Stage M's family snapshot) it refuses only what one of the `outsiders`
reaches too. A volume or a mesh, which a program can write to, counts as a list does, and a view of
a mesh's array as a list that holds the mesh. It skips
frozen scopes, the built-in class dicts and every other read-only `data_object`, and
refuses data work, a release backlog, an `on_complete`, a future with an owner, an inline call's
future (whose outcome every await of the call shares) and a lock wait outright. The report's
verdict (`isolated`, `shared`, `refused_kind`, `opaque`, `too_large`), kind, pid and path say
what and where; `message()` gives, say, "move: pid 12 shares a list (global_env.acc[3])".
`take_tracking` and `retrack` carry an isolated process's tracked objects from one cycle registry
to another ([Reference cycles](#reference-cycles)).
`async_scheduler::post_process` (any thread) posts a spawn entry or an adopt; it returns false,
and leaves the entry with its caller, when the target is routed out or being destroyed.

**Gotchas.**
- **A move needs `rebind`.** Without it the process is `not_movable`, and `fork` and `restore`
  never pass one on. `rebind` must point everything the process's natives captured at the target
  group: a native still pointing at the source calls it from the target's thread. A process whose
  natives capture what `rebind` can't reach (Ariadne's providers, pycvc's natives) must not be made
  movable.
- **Anything held outside refuses it** (`shared`): an unfrozen base two processes share (freeze it
  once it is built), the `execute_options` or env a host kept after `execute`, a value the host
  holds, a `keep_alive` something else holds too (the walk's `opaque`). A garbage cycle that
  points into the process refuses until it is collected: the move collects once and walks again.
- **Messages don't move.** A message pending on one of the process's keys stays at that key's home.
  A group with no channel prefix is, by default, an island: the home of every key no prefix
  covers. So between two islands the moved process receives from the target's queue, and what was
  left in the source's stays there. Give its keys a home both groups reach: a prefix ([Messages and
  control across groups](#messages-and-control-across-groups)), or groups made with
  `exec_group::options::island` false, which home no key themselves and send a key no prefix
  covers to group 0 (as Ariadne's action groups and S3b's spawn groups do).
- **A heap measurement in flight refuses it** (`data_work`), so a process with `max_memory` is
  refused now and then: post the move again.
- **The target** is an `exec_group` of the source's app, with the same lock manager (an app's
  groups have it), never group 0; a scheduler outside the app's routing moves nothing.

#### Isolated spawns (`spawn-isolated`)

Threaded execution's S3b (STATE_EXEC_THREADED.md 4.12, 4.15; the rules are the comment at the top
of `<cvc/core/spawn_set.h>`). `(spawn-isolated script [name] [priority] [args])` starts a child as
`spawn` does (its name, priority, uid, owner, parent and floor), with three differences: its
`args`, when given, are an isolating copy (as `state-data-set`'s, the caller's data work; a closure
at any depth raises before anything starts) bound as `args` in its env; its frame account is its
own; and when the caller's owner has a **spawn set**, the child runs in one of the set's groups,
on another thread when the pool has workers. Without a set it runs in the caller's own scheduler,
with the same results and steps, and the first such spawn of each scheduler is logged.

A host makes the set for an owner, with all its groups at once, and owns it. In C++:

```cpp
#include <cvc/core/spawn_set.h>

cvc::spawn_set::options so;
so.groups = 4;                                 // 0: the pool's threads, at least 1
so.how = cvc::spawn_set::drive::listed;        // or frame (exec_pump_frame), attached
cvc::spawn_set kids(app, "sim", std::move(so)); // owner "sim": its programs' children go here
// pump kids.groups() with the parent's own group in each pump_all
```

- **Placement**: the set's group with the fewest live processes, ties by creation order. The
  caller draws the pid, writes the directory and posts a spawn entry, which the group turns into
  the child at its next drain. A spawn entry adds no step.
- **The child's context** is the set's `options::context` when given, else the parent's own
  `spawn_context`, else `make_spawn_context()`'s default, each made on a view of the parent's
  context whose `sched`, `host` and `tracker` are the target group's and whose `document` is null
  (unless `document_scope::shared_across_threads()`). So a child shares no value with its parent:
  they talk by messages and through the tree.
- **Messages**: a child resolves its channels under its parent's chroot. The set's groups have no
  prefix and are not islands, so a key no prefix covers goes to group 0: the parent receives its
  children's messages only when its own group is the home of its chroot (a channel prefix covering
  it, as an isolated document's group and a pooled `Exec`'s group have) or it runs in group 0.
- **Movable** children are those whose spawn context says `spawn_setup::movable`:
  `make_spawn_context()` over its own base with no `after_register`, or a host's
  `make_spawn_context(base, hook, spawn_flags{true})`, its promise that its bindings capture no
  scheduler, host or group. Their scheduler is a forwarder that follows them
  (`group_scheduler_ref`), and `pool.move`, forced moves and the move control above move them.
  Ariadne's and pycvc's children are never movable in Stage 3.
- **`inspect`** of a live child gives the row its group published; of an ended one, the set's row
  (status only) from its last 1024.
- **Teardown**: `~spawn_set` closes the set (a spawn then raises `RuntimeError`), waits for spawns
  in flight, unregisters, and destroys its groups, killing and reaping their children; it kills
  nothing outside them, so a host that needs every process of the owner gone calls
  `app.exec_pool().kill_owner(owner)` first, which since S3b also waits for spawn entries still in
  flight. Destroy the set before the app, on the host thread, outside a pump of its groups.
- **Gotchas.** A host that keeps the parent in a plain island group with no prefix never sees the
  children's messages. A mount's or account's frame budget does not cover isolated children. One
  set per owner, and owner `""` has none, so unowned programs (a plain pycvc `Exec`'s) always fall
  back. The set reaps nothing: reap its groups' ended children between pumps, as Ariadne's sweep
  and pycvc's batch do. A drain applies every spawn entry queued at a group, uncapped, so a host
  that calls `spawn()` from threads of its own while the groups are driven paces itself.

#### `ExecPool` or several `Exec`s

From Python there are two ways to run programs at once (`bindings/pycvc/README.md`):

- **Several `Exec`s**, each `run()` on a Python thread of its own. Each `Exec` is its own
  scheduler, with its own pid counter and an unchrooted context. Use it for long-lived programs
  that each want their own thread, their own `Exec` calls (priorities, lock queries) and their own
  run loop.
- **`pycvc.ExecPool(app, threads=8)`**, `run_all(programs)`: a batch of independent programs on the
  app's pool, the GIL released once for the whole batch, on the pool's workers instead of Python
  threads. Its pooled `Exec`s are chrooted at `<prefix>.<i>` and reused, so their top-level
  definitions persist from program to program unless `fresh_env=True`, and they are not exposed.
  Use it for many short programs, as a `concurrent.futures` executor would be used. Its batches run
  in fork-join rounds by default; with `mode="continuous"` there are no rounds: the batch attaches
  the pooled groups to the app's pool, the workers pump each whenever it has work, and a pooled
  `Exec` whose program ends starts its next at once, which suits batches of uneven programs (S2a's
  A/B: 10.3% ahead on uneven groups). The results, errors and `close()` rules are the same; the
  idle rule is read at the batch's looks, at least every `idle_timeout / 4`, and keys outside the
  chroots (group 0) are drained at most 50 ms apart (`bindings/pycvc/README.md` has the
  differences).

Either way a registered Python function takes the GIL for its call, so programs that call Python
serialize on it, and pure-DSL programs run in parallel.

---

## 4. Process Management

### Pause, Resume, Kill

```cpp
sched.pause(pid);    // suspends the process
sched.resume(pid);   // resumes it
sched.kill(pid);     // immediately terminates

// Adjust limits at runtime
sched.set_max_steps(pid, 5000);
sched.set_max_time(pid, 10.0);
sched.set_max_memory(pid, 2 * 1024 * 1024);
sched.set_max_messages(pid, 200);
sched.set_priority(pid, -10);
```

These, and every other scheduler call not named below, belong on the thread that steps the
scheduler (or to a time when nothing steps it).

### From Another Thread: `stop()` and `post_control`

Besides the async scheduler's `post_message()`, four calls may come from any thread
(docs/STATE_EXEC_THREADED.md 4.12): `stop()` and `is_running()`, and `post_control()` and
`has_pending_control()`.

- **`stop()`** ends `run()` (and the async scheduler's `sync_run`) at its next check, between
  steps. On the sync scheduler it also ends an idle `run()`'s wait at once. Once `is_running()`
  reads true, a `stop()` ends that run. A `stop()` made while no run is active is discarded,
  since a run starts by clearing it. The sync `stop()` holds its own reference to the wakeup it
  notifies, so the scheduler may be destroyed as soon as `run()` returns, even while `stop()` is
  still notifying. `stop()` is not async-signal-safe (it notifies the idle wait, which takes a
  lock on POSIX): a signal handler sets a flag of its own, as `cvc serve` does, and the loop acts
  on it.
- **`post_control(pid, cmd)`** queues a command for process `pid`, and returns true once queued.
  The scheduler applies it between steps, on its own thread.

```cpp
control_cmd cmd;                       // any thread
cmd.what = control_cmd::kind::kill;
cmd.done = [](bool killed) { /* on the scheduler's thread, between steps */ };
sched.post_control(pid, std::move(cmd));
```

| `cmd.what` | Applied as | `done` gets |
|---|---|---|
| `kill` | `kill(pid)`: the reason is `killed_by_user` | what `kill` returned |
| `pause`, `resume` | `pause(pid)`, `resume(pid)` | what the call returned |
| `signal` | `send_signal(pid, cmd.signal)`: `"SIGKILL"` kills | what `send_signal` returned |
| `set_priority` | `set_priority(pid, cmd.value)` | what `set_priority` returned |
| `query` | `cmd.query(sched)`, which must not throw | nothing: a query has no `done` |
| `kill_owner` (async, S2b) | `kill_owner(cmd.owner)`; the pid is not read (what `pool.kill_owner` posts) | true |
| `move` (async, S3a) | detach `pid` (-1: each movable ready process) and post its adopt to `cmd.move->to_handle` ([Moving a process between groups](#moving-a-process-between-groups)); the sync scheduler refuses it | true once an adopt was posted |

- **Host paths.** Each command is the direct call a host makes, unchecked: no permission or
  floor check. An unknown pid is found then, so its `done` gets false. A pid this async scheduler
  moved to another group (one of its last 4096 moves, S3a) is posted on to that group at the post,
  by the posting thread, with its `done`, and `post_control` returns what that post returned
  ([Moving a process between groups](#moving-a-process-between-groups)).
- **`done`** is optional. It is called once, on the scheduler's thread (the target's, for a
  command posted on after a move), with what the direct call returned, or with false from the
  scheduler's destructor for a command never applied, or with false on the posting thread inside
  `async_scheduler::post_control` when the pid moved to a group that has closed since. It must
  not throw, block or take the GIL; one that throws anyway is not called again (it is taken from
  the command before it is called). The destructor refuses what is queued until nothing is left,
  so a command a `done(false)` posts while the scheduler is being destroyed gets `done(false)`
  too, rather than being dropped.
- **Order.** Commands are applied one at a time, first in, first out, at the next step boundary:
  the sync scheduler at the top of `step()` and of each iteration of `run()`'s loop, before it
  tests for a runnable process (so resuming the only process, or killing the last one, takes
  effect in a run with nothing else to do); the async scheduler at its next drain (a step's, or
  `drain_ingress()`), in the order they were posted with its messages (and, across groups, router
  entries and, since S3a, posted processes: spawn entries and moved processes' adopts; four kinds
  in one ordered ingress), before that drain's settled async calls. (Before threaded execution's
  S2b the async drain applied its messages and settled calls first, whatever the order they were
  all posted in: a command posted before a message now sees the message not yet delivered.)
- **A command that throws** (a kill releases locks and cancels async calls, which can write the
  tree, whose slots may throw) gets `done(false)`, unless its call had returned (a kill that killed
  before it threw gets `done(true)`). What was posted after it (commands, and on the async
  scheduler messages too) stays queued, in order, ahead of later posts, and the exception leaves
  the step.
- **A pool's `post_control(pid, cmd)`** (`app.exec_pool()`, S2b) posts the command to the group
  the app's pid directory has `pid` in, with the same rules there; it returns false, and `done` is
  never called, for a pid the app does not know or a group being destroyed ([Messages and control
  across groups](#messages-and-control-across-groups)).
- **Wakes.** A post ends the sync scheduler's idle `run()` wait, and wakes a driver blocked in
  the async scheduler's `wait_for_work()`. `has_pending_control()` (any thread) is true while a
  posted command waits: from the post until the batch that took it has been applied, refused or
  put back, and then for as long as anything is still queued. A loop that steps only while
  something is runnable steps for one too, as `cvc serve` does (`has_runnable() ||
  has_pending_control()`). There a step that throws (a posted command that throws) is logged on
  stderr as `exec: <what>`, the server goes on, and the commands after it stay queued.

pycvc's raw schedulers follow the same rule: of their calls only `stop()`, `is_running()` and
the async scheduler's `post_message()` may come from another Python thread
(`bindings/pycvc/README.md`; pycvc wraps no `post_control`). Since Stage 1a the rest raise
`RuntimeError` "scheduler: another thread is pumping it" while another thread pumps the scheduler
([The pump owner](#the-pump-owner)).

### Forking

```cpp
int parent = sched.execute(std::string("(begin 1 2 3)"), opts);
sched.step(); // advance parent at least one step

int child = sched.fork(parent);
// child inherits: priority, uid, gid, max_steps, max_time, evaluator state
// child.parent_pid == parent

auto results = sched.run();
// Both parent and child complete independently
```

From the DSL, `(fork)` forks the process running it: it returns the child's pid in the parent and
0 in the child, and the child has the parent's owner, so a host reaping the owner's processes
(`kill_owner`) reaps it too. Inside `with-lock` it raises `LockError` (the child would run in a
section it doesn't hold). Inside a native function's data job it raises `RuntimeError` with
`reason` `"data-job"`: a job that calls `fork` from its own step, as a host's script slice can, or
a generator's body that forks. The call at the top of the process's stack waits on that job, which
lives on the native stack, so a child could not finish it. Both schedulers' `fork(pid)` return -1
there too, for a host's code that forks the stepping process from inside a job.

### Signals

```cpp
execute_options opts;
opts.signal_handlers["SIGUSR1"] = parse("(begin (state-set \"got-signal\" \"yes\"))");
int pid = sched.execute(std::string("(begin 1 2 3 4 5)"), opts);

sched.step();
sched.send_signal(pid, "SIGUSR1");  // handler runs before next step
sched.send_signal(pid, "SIGKILL");  // immediate termination
```

### Process Lifecycle (from DSL)

Programs can manage other processes using DSL intrinsics:

```lisp
;; Spawn a child process
(set child-pid (spawn "(begin (state-set \"child.done\" \"yes\") 42)" "child-worker"))

;; Spawn an isolated child: a copy of its args, an env of its own, and, when the caller's owner
;; has a spawn set, another group (else this scheduler; see "Isolated spawns")
(set kid (spawn-isolated "(msg-send \"kid.out\" (str (+ (nth args 0) 1)))" "kid" 0 (list 41)))

;; Fork the current process
(set cpid (fork))

;; Query own identity
(self-pid)      ;; => 1
(self-uid)      ;; => "alice"

;; List all processes: pid, name, status, priority, uid, steps and scope
(ps)            ;; => list of dicts [{pid: 1, name: "...", status: "running", ...}, ...]

;; Inspect a specific process
(inspect 2)     ;; => dict with full process_info, scope included

;; Control other processes: #t when done (or, in another group, requested), #f for a pid the
;; caller cannot reach
(pause 2)
(resume 2)
(kill 2)

;; Query resource usage
(memory-usage)   (memory-limit)
(time-elapsed)   (time-limit)
(step-count)
(message-count)  (message-limit)

;; The wall clock: seconds since the Unix epoch (UTC), a float
(time-now)      ;; => 1794211200.25

;; System identity
(cluster-id)    ;; => "cluster-1"
(node-id)       ;; => "node-A"
(scheduler-stats)  ;; => {total: N, running: N, ...}
```

**Which process they report on.** The resource readers (`time-elapsed`, `time-limit`,
`step-count`, `memory-limit`, `message-count`, `message-limit` and the message-byte pair) and
`state-watch` / `state-unwatch` speak for the process the scheduler is stepping, as `self-pid` and
`budget-usage` do. Only with no step running (a bare evaluator, a unit-test context) do they use
the context's own `proc` and `pid`. A host that runs many programs on one shared scheduler, such
as Ariadne's action and resident lanes, gives each context a placeholder process. Before this
rule those readers reported 0 there, so a loop bounded by `(time-elapsed)` never ended, and a
watch was registered for pid 0 and never fired. `memory-usage` reads the context's tracker,
which such a host keeps per program.

**Which processes they reach: the owner rule** (threaded execution's S2b; STATE_EXEC_THREADED.md
4.5). A process's `owner` (`execute_options::owner`, kept by its forked and spawned children;
`process_info::owner`) decides what its `ps`, `inspect`, `kill`, `pause` and `resume` reach. A
process with no owner (`""`), and a host's context, sees and controls every process of its
scheduler, as before. A process with an owner sees only its owner's: `(ps)` leaves the others' rows
out, `(inspect pid)` gives `nil` for one, and `(kill pid)`, `(pause pid)` and `(resume pid)` give
`#f`, as for an unknown pid. Across execution groups only an owned process reaches anything: a
`kill`, `pause` or `resume` of a pid of its own owner in another group of the app is passed to that
group and returns `#t` for "requested" (even where the call there would give `#f`), landing at that
group's next drain; any other pid in another group gives `#f`. An owned process's `(ps)` lists its
own group's rows first, in pid order, then its owner's processes in the app's other groups as each
group last published them, in pid order, with the same keys (threaded execution's S2c); a process
made since its group's last publish is not listed yet. `inspect` of a pid of the caller's owner in
another group gives the row that group last published, with `elapsed_time` and `memory` among its
fields, and of an ended child of its owner's spawn set, the set's row (S3b, [Isolated
spawns](#isolated-spawns-spawn-isolated)). `set-priority` and `get-priority` reach a process in
another group by a narrower rule, the same owner and the same uid ("Changing and reading" under
[Priorities](#priorities)). Ariadne gives every process of a document its Runtime's owner tag, and
pycvc's `ExecPool` each pooled `Exec` its own, so documents and pooled `Exec`s reach only their own
processes.

**Whose a process is: `scope`.** Every `(ps)` and `(inspect)` row, and `process_info::scope`,
says which part of its owner a process runs in: its chroot (`execute_options::root_path`)
relative to its owner's root (`execute_options::owner_root`), written by `process_scope`. A
chroot equal to the owner's root is `""`, one under it is the rest of the path, one outside it is
written whole after a `/`, and with no owner root the scope is the chroot itself. A plain host
gives neither, so its rows' scope is `""`. An Ariadne Runtime gives each process it starts its
context's chroot and the document's prefix as the owner's root, so a document's own programs
are `""` and a loaded document's are `includes.<as>` (`includes.<as>.<i>` for a repeated mount):
a Processes view names each row's application from it (docs/roadmap/ARIADNE_SHELL.md 4.10,
`components/dev/processes.ari`). A spawned or forked child keeps its parent's owner root and
chroot, so it has its parent's scope. The cluster's process rows (`exec_coordinator`'s
`serialize_process_info`) carry it, and a snapshot keeps its owner root (`encode_process`).
Coordinator migration does not carry it yet (section 9).

**A frame budget several processes share: `frame_account`.** `execute_options::account` gives a
process a `frame_account` (process.h): the steps and seconds of evaluation it and the others given
the same account may use between two frame boundaries, and the memory they may hold. A child that
`spawn` or `fork` makes keeps its parent's. A `spawn-isolated` child has none (S3-Q4), so the
parent's budget doesn't reach it; its own caps (section 7) still do. The async scheduler charges
each step's steps and seconds to the account and ends a run (Stage S) at its limit. Once the
account is spent, each of its processes parks at its next pick, or right after the step that
spent it, as `(await)` parks it (`awaiting_frame`), and it is never killed for it.
`wake_awaiting()`, which a driver calls once a frame, starts a new frame on every account the
scheduler has seen before it readies them. `memory` is the host's to write: the scheduler
measures the heap share (heap.h) of a process whose account has a memory cap, with no limit of its
own (`process::measures_heap`), and past the cap the account is spent until the host's sum comes
back under. The limits can change at any time, from any thread. An Ariadne mount's budget is one
(docs/roadmap/ARIADNE_SHELL.md 4.11). The sync scheduler ignores it, and a snapshot does not
carry it.

**What a spawned child sees.** A child always keeps its parent's `owner`, so a host that reaps
a document's processes with `kill_owner` reaps its children too, and its parent's caps (section
7). Its environment depends on the host (docs/STATE_EXEC_THREADED.md 4.15):

- With no spawn context, the child gets the bare builtins: no intrinsics, so `(state-get ...)`
  in the child is a `NameError`. This is what a context built by hand gets unless it sets one.
  A child whose stdio is bound (IO-2: a parent's binding, or `spawn-opts`' `"stdio"`) gets
  `make_spawn_context()`'s instead, as `spawn-isolated`'s does, since the bare builtins' `print`
  never reads a binding.
- With a spawn context (`intrinsics_context::spawn_context`), the callback gives the child its
  environment and a context of its own. The child's process keeps that context alive until the
  process is reaped. Ariadne's actions, residents and init scripts, pycvc's `Exec` and
  `make_spawn_context` all install one.

A C++ host that registers the plain intrinsics installs the ready-made callback:

```cpp
intrinsics_context ictx;  // sched, root (apply_chroot), uid, channels, lock fields, ...
ictx.spawn_context = make_spawn_context();  // or make_spawn_context(base, after_register)
register_intrinsics(env, &ictx);
```

Each child then gets a context copying the parent's:

- scheduler, root and chroot (with `root_pins`, below in [The State Tree](#5-the-state-tree)),
  and tracker;
- identity, channel policy and document;
- lock fields (`lock_wait_allowed`, `lock_default_timeout`);
- the callback itself, so grandchildren get one too.

The child's environment is `environment::extend(base)` with the intrinsics registered in it,
then `after_register(env, ctx)`, the host's own bindings. A null `base` is one default
environment, shared by the callback's children and frozen once built (since S3b). A program's
`set` binds in its own scope either way, so nothing changes for DSL code. The freeze lets the
isolation walk skip the base, which is what makes those children movable; a host's
`environment::set_existing` on a child's env now shadows a name the base binds instead of writing
it into the base; and a write into the base itself throws `std::logic_error`. The child's
scheduler is the parent's `sched->resolved()`: the group's own scheduler, never a movable parent's
forwarder. Without an `after_register`, over its own base, the callback's children are
movable when a spawn set places them ([Isolated spawns](#isolated-spawns-spawn-isolated));
`make_spawn_context(base, after_register, spawn_flags{true})` makes them movable whatever the base
and hook, as the host's promise that its bindings capture no scheduler, host or group.

### Priorities

Every process has a base priority, a Unix nice value from -20 (best) to 19 (worst), given at
submit (`execute_options::priority`, `spawn`'s third argument; 0 by default). What it does depends
on the scheduler's policy, and under a priority policy a lock holder can run at a better priority
than its base. The full rules are in [STATE_EXEC_LOCKS.md](STATE_EXEC_LOCKS.md) sections 6.2
(inheritance) and 7 (changes and permissions).

| Policy | The pick |
|---|---|
| `round_robin` (the default) | every runnable process in turn: priorities are stored and reported, and change no pick |
| `priority` | the lowest pid at the best effective priority |
| `priority_rr` | round robin among the processes at the best effective priority |

Both priority policies are strict: while a better process is runnable, a worse one does not step.
With runs (`slice_steps` above 1, "Runs: Several Steps a Pick" above) the best level is run
within one step, and the lowest-pid pick within a level holds at each pick only: a run goes on
while a lower pid at its own level becomes ready.

**Changing and reading.** `(set-priority p)` changes the caller's base priority, and
`(set-priority pid p)` another process's. Each returns `#t` when applied and `#f` for a pid the
caller may not see (unknown, ended, or out of reach under the rules below), and raises
`PermissionError` (with `pid` and `priority`) for a raise past the floors. `p` must be an int in
-20..19, else `ValueError`: nothing is clamped. `(get-priority [pid])` returns
`{base effective floor policy}` for the caller or a process it may see, else `nil`; `policy` is
the policy's name. Under `round_robin` a change is stored and reported, and `effective` is the
base.

```lisp
;; under priority_rr, in a process submitted at 0 with no host floor
(get-priority)          ;; => {"base": 0, "effective": 0, "floor": 0, "policy": "priority_rr"}
(set-priority 5)        ;; => #t: a process may always lower itself
(set-priority 0)        ;; => #t: and come back, down to its floor
(set-priority -1)       ;; PermissionError: past its floor
(set-priority 20)       ;; ValueError: out of range

(set kid (spawn "(msg-recv \"kid.go\")" "kid" 3))
(set-priority kid 10)   ;; => #t: its own child
(set-priority kid 0)    ;; => #t: raised back to the worse of the two floors, not past it
(set-priority 9999 0)   ;; => #f: no process it may see
```

**In another execution group** (threaded execution's S2c; STATE_EXEC_THREADED.md 4.5). A pid in
another group of the app is reached only by an owned process, and only when it has the caller's
owner and the caller's uid and has not ended: descent by `parent_pid` counts only within one
group, so a child with another uid in another group is out of reach. Anything else gives `#f` and
`nil`, as an unknown pid does, and so does a pid whose process moved to another host.
`set-priority` checks the change against the row the target's group last published: a raise past
the floors raises `PermissionError` there, in the caller. Otherwise it posts the change to that
group and returns `#t` for "requested", as `kill` does across groups, and the target's group
checks it again against its live table at its next drain. A refusal there (the process ended
meanwhile, say) is silent: the caller has its `#t`, the priority is unchanged, and the target's
scheduler counts it in `ingress_counters().priority_refused`. `get-priority` gives that group's
published row, as of its last publish (`nil` before its first). A sandboxed Ariadne program's
`set-priority` and `get-priority` reach only its own processes in its own scheduler (ARIADNE.md
§10.3, "The sandbox").

**Floors.** Every process has a `priority_floor`, the best priority it may ask for: its submit
priority, unless the host gives one (`execute_options::priority_floor`,
`set_priority_floor(pid, floor)`, or an `exec_coordinator`'s `resource_policy::priority_floor`).
Fork copies the parent's floor, a host's included.

- **Itself.** A process may lower itself freely and raise itself down to its floor, never past
  it: one that demoted itself can come back, never above what its host gave it.
- **Another process.** It may see another process of the same owner (unowned hosts count `""` as
  one owner) that has its uid or descends from it by `parent_pid` within 64 hops, through live
  processes (an orphan no longer descends from its grandparent). It may lower such a process
  freely, and raise it only down to the worse of the two floors, the target's and its own.
- **`spawn`'s priority.** Under `priority` and `priority_rr` a spawn asking for a priority better
  than the caller's floor gets the floor instead, counted in `scheduler_stats::priority_clamped`,
  and the child's floor is the caller's, so a child spawned at a worse priority can be raised back
  to it. Under `round_robin`, unless the host gave the caller a floor, the requested priority is
  stored unchecked, as before priorities could change, and the child's floor is the priority it
  was spawned at. A floor the host gave clamps under every policy, and the process's forked and
  spawned children inherit it as a host's floor. A host's own spawn (no process stepping) is
  unchecked.

**Inheritance under locks.** Under `priority` and `priority_rr` only, a process runs at the best
of its own base and the bases of the processes it blocks, directly or through other waiters (a
process queued behind a waiter the holder blocks lends to the holder too), up to 8 edges of the
wait-for graph. So a low-priority holder that a high-priority process waits for runs ahead of
medium-priority work until it releases, instead of starving the waiter behind it. The value is
exact at every step: the lock manager recomputes it whenever a request queues, is granted or
cancelled, a lock is released, a process ends or a base changes, so a boost is withdrawn at once,
down the whole chain, when the waiter times out or is killed or the holder releases.
`set-priority` on a boosted holder changes its base only: it keeps running at the boost while it
blocks the better waiter. The boost shows in `get-priority`'s `effective` (a holder at 10 that a
-10 process waits for reports `{"base": 10, "effective": -10, ...}`) and in `inspect`'s
`effective_priority` (its `priority` stays the base, and `priority_floor` is the floor); `ps`,
snapshots and migration carry only the base. Under `round_robin` nothing is lent or inherited.

**Hosts.** A host's calls are unchecked, and belong on the thread that steps the scheduler:

```cpp
sched.set_priority(pid, -5);        // the base; no range or floor check; false for an unknown pid
sched.set_priority_floor(pid, 0);   // a host's floor: its spawns clamp under every policy
auto pi = sched.get_priority(pid);  // priority_info{base, effective, floor, policy}

control_cmd cmd;                    // from another thread: applied between steps
cmd.what = control_cmd::kind::set_priority;
cmd.value = -5;
sched.post_control(pid, std::move(cmd));  // the other kinds: "From Another Thread", above
```

`exec_coordinator::admin_set_priority(pid, node, p)` reaches the named node's scheduler the same
way. pycvc's `Exec.set_priority(pid, p)` and `Exec.get_priority(pid)` (a dict, or `None`) may be
called from any thread. A scheduler's policy is fixed when it is built: the constructor's
argument, pycvc's `Exec(app, policy=...)`, or, for `app::exec_scheduler()` and an `Exec` built
with `policy=None`, the app tree's `state_exec.policy` (`round_robin`, `priority` or
`priority_rr`), read when that scheduler is first built. Unset, it is `round_robin`, as before;
an unknown value is logged and `round_robin` used; changing the setting later changes nothing.

**OS thread classes** are a different thing: `cvc::thread_class` (`background`, `utility`,
`normal`), with `set_current_thread_class` and `set_process_class` in
`cvc/core/thread_class.h`, asks the OS for less of the machine for a thread or for the whole
process. They are for hosts only (no DSL intrinsic reaches them) and never go above normal;
`state_exec.process_class` applies one when `app::exec_scheduler()` is first built. See
[THREAD_POOL.md](THREAD_POOL.md#thread-classes).

---

## 5. The State Tree

Programs interact with a shared `cvc::state` tree via intrinsics.
The state tree is a hierarchical key-value store where any node can
hold a string value and have named children.

### Connecting Programs to the State Tree

To use state intrinsics, processes need an `intrinsics_context` wired
to the scheduler and state root.  When using `exec_coordinator`,
this is automatic.  For local-only usage:

```cpp
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>

using namespace cvc::state_exec;

cvc::app app_ctx;
scheduler sched;
memory_tracker tracker;

// Create an environment with builtins + intrinsics for a process
process_ptr proc = make_process();
proc->pid = 1;
proc->status = process_status::ready;

intrinsics_context ictx;
ictx.sched      = &sched;
ictx.root        = &cvc::state::instance(app_ctx);
ictx.tracker     = &tracker;
ictx.proc        = proc;
ictx.pid         = 1;
ictx.uid         = "alice";
ictx.cluster_id  = "cluster-1";
ictx.node_id     = "node-A";

environment_ptr env = builtins::make_default_environment();
register_intrinsics(env, &ictx);
```

**The context keeps its root alive** (docs/STATE_EXEC_THREADED.md 4.8). `apply_chroot(ictx,
tree_root, path)` pins the chroot node and every ancestor up to the tree's root in
`ictx.root_pins` (`back()` is `root`). A host that assigns `ictx.root` directly, as above, gets
the same on the context's first state intrinsic (`pinned_root`), so it assigns only a node it
keeps alive at that moment, on the context's scheduler thread. Each state intrinsic then holds
the nodes it walks below the root, and a write holds that chain to its end, so a node another
thread deletes meanwhile is freed only once nothing holds it. Of the writes that span several
slices, `state-from-json` and `state-set-tree` hold their target's chain for their whole life;
`state-set` of a list and `state-data-set` hold the root's chain while their data job runs, and
walk to the target when they write. A chain is let go of leaf first (`cvc::pin_vector`), so a
node held in one dies while its ancestors live. A hold on a single node (a `state-get`'s read,
`state-json`'s node, a watch's root) does not keep that rule: if another thread unlinks one of
its ancestors meanwhile, the node can outlive it. A context keeps its chain for its whole life: if
its chroot is deleted, the context's programs go on reading and writing the detached subtree,
which nothing else sees, until the context goes.

### State Tree Operations (DSL)

```lisp
;; Write a value
(state-set "myapp.config.timeout" "30")

;; Read it back
(state-get "myapp.config.timeout")   ;; => "30"

;; Write and read typed: an int node, read back as an int (what <- and ref call; see Places)
(state-put "myapp.config.retries" 3)
(state-ref "myapp.config.retries")   ;; => 3

;; Check existence
(state-exists "myapp.config.timeout")  ;; => true

;; List every node under a node, by its full path: descendants too, in pre-order
(state-children "myapp.config")   ;; => ("myapp.config.timeout")
(state-set "myapp.users.ann.role" "admin")
(state-children "myapp.users")    ;; => ("myapp.users.ann" "myapp.users.ann.role")

;; Delete a node and its subtree
(state-delete "myapp.old-data")

;; Store a structured value on a node's data channel (a copy), and read back a copy
(state-data-set "myapp.blob" some-value)
(state-data-get "myapp.blob")

;; A subtree's values as JSON, and back: the document cvc::state::json() writes, keyed by paths
;; relative to the node ("" for the node itself). Both run as sliced data steps.
(state-json "myapp.config")   ;; => "{\n    \"timeout\": \"30\"\n}\n"
(state-from-json "myapp.copy" (state-json "myapp.config"))

;; A value of dicts, lists and scalars (what json-parse makes) as a subtree
(state-set-tree "feed" (json-parse "{\"items\": [{\"text\": \"hi\"}, {\"text\": \"yo\"}]}"))
(state-get "feed.items")          ;; => "2", the list's length
(state-get "feed.items.1.text")   ;; => "yo"
```

`state-put` and `state-ref` keep a value's type with its text: they are what `(<- @path v)`
and `(ref ...)` call, and [Places](#places-----and-ref) gives their rules.

A node holds text, so `state-set` turns any other value into text. A string is stored as it is.
An int is stored as its digits (`10` as `"10"`). A float is stored as the shortest text that
reads back as the same number: `1234567.5` as `"1234567.5"`, `0.1` as `"0.1"`, `1e21` as
`"1e+21"`, `(+ 0.1 0.2)` as `"0.30000000000000004"`. Of the fixed and scientific forms the
shorter is stored, so `100000.0` is `"1e+05"`. `true` and `false` are stored as `"true"` and
`"false"`, and `nil` as `""`. A list or dict is stored as it prints; a structured value
belongs on the data channel (`state-data-set`). `str` and `str-concat` write a float the same
way, so `(state-set "x" (str 1234567.5))` also stores `"1234567.5"`.

**`state-delete`** unlinks its one node, with its subtree, from the node's parent, at once
(`state::removeChild`). The parent's `childChanged` fires once, and `expiring` never does. The
walk is physical, as the expiry natives' is: a link node is deleted, not its target. An empty
path, or one with nothing there, does nothing, so a chrooted program can't delete its own root.
It sweeps nothing else: a node marked with `state-expire` stays until a sweep removes it
([State Expiry](#state-expiry)). The subtree is freed once nothing holds it: a process on
another thread that is reading it keeps it alive until it is done.

`state-json` returns nil for a missing node and reads through a transparent link, as
`state-get` does. `state-from-json` writes through a writable transparent link, as `state-set`
does. It sets every non-empty string, number, `true`, `false` and `null` at its key, and returns
nil. It checks the whole document before it sets anything, so a malformed document changes
nothing. Its errors name the line, as in `state-from-json: line 3: expected ':'`.

A typed value keeps its type through the document. `state-json` lists each value with a type
name (one written by `state-put`, `(<- "path" v)` or a C++ typed write) in a last `".types"`
entry, by type: `".types": {"int": {"n": ""}}`. `state-from-json` writes those values with their
types, so `(state-ref "copy.n")` gives an int again. A document without the entry loads as
text. Readers that don't know the entry (older libcvc versions, boost's `read_json`) skip it,
since all its values are empty, and load every value as text. `cvc::state::save()` and
`restore()`, and Ariadne's `save_state` and `restore_state`, write and read the same document.

`state-set-tree` writes a value as the subtree at its path, so Ariadne's binds and `repeat:` can
show it (docs/ARIADNE.md §10.4):

- A dict's keys and a list's indices (`0`, `1`, ...) name child nodes. A scalar is a node's
  value as `state-set` writes it: `true`/`false`, digits, a float in its shortest round-trip
  form (`0.30000000000000004`), the string itself, and the empty string for nil.
- A list's node holds its length, so `repeat: (state-get "feed.items")` repeats a widget per
  element. A dict's node holds the empty string.
- It replaces the subtree: a child the value doesn't name is removed with its subtree (unlinked
  as `state-delete` unlinks a node, a unit of work apiece, where the sweep it replaced counted
  what it removed), and a node whose text doesn't change isn't written, so its watchers don't
  fire.
- It checks the whole value before it writes anything, so a value it can't write changes
  nothing, not even the node at its path. A key must name one node: not empty, no `.`, and no
  space at either end (paths are trimmed). Anything but nil, a bool, a number, a string, a list
  or a dict is a `TypeError`; a bad key, a list or dict that contains itself, or nesting deeper
  than 512 levels is a `ValueError`. So is an empty path: replacing the root's subtree would
  remove everything else the program can reach.
- It writes through a writable transparent link, as `state-set` does, and returns nil. Both
  passes run as sliced data steps; a reader between two slices of the write sees part of it.

#### The data channel

`state-data-set` stores a value on a node's data channel, and `state-data-get` returns a copy of
what is stored, so a program never shares a list or dict with the tree (docs/STATE_EXEC_THREADED.md
4.3, 5 item 2):

- **Stored as they are:** nil, booleans, numbers, strings and symbols; a `bytes` value as its raw
  octets (what the `?data` URI channel and the HTTP cache read and write).
- **Copied:** anything else, as an isolating copy. Lists and dicts are copied, keeping their
  sharing and cycles, so a list changed after it was stored no longer changes what
  `state-data-get` returns. A volume or a mesh gets an object of its own that shares the voxels or
  points; a program's first write to its own copies them, so the stored one never changes
  ([`volume`](#module-volume-14-functions), [`mesh`](#module-mesh-8-functions)). A view of a mesh's
  array is stored with a mesh of its own. Any other `data_object` is shared, under its
  read-only contract. A built-in exception's instance is copied, and its class dict shared, since
  it is read-only (above): an exception read back with `state-data-get` can be stored again, and
  so can one restored from a snapshot and one that passed through Python (a Python function's
  return value, an element of a list it returns, `pycvc.make_exception`'s result by class name or
  class dict). Both relink a copy of exactly a built-in class's shape to the class itself, by the
  same rule (`builtin_class_of_copy`, `exceptions.h`). The node is written once, when the whole
  copy is made.
- **Refused, at any depth:** what runs code or holds a process's state. The `RuntimeError` names
  it: `state-data-set: cannot store a closure`, `... a native function`, `... a generator`,
  `... a future`, `... a lock form` (`with-lock` itself) and `... a lock wait`. The article
  follows the kind: "a" before a consonant, "an" before a vowel. Below the top level the text
  ends with ` (nested in a list)` or ` (nested in a dict)`, as in `state-data-set: cannot store a
  closure (nested in a list)`. A refused value leaves the node as it was.
- **Object instances are stored by their class's names** (DI-1..DI-7 below). An instance of a
  user class is stored as its fields and its class's chain of names, never its methods, which
  are closures over the environment `defclass` ran in, the writing program's live one.
  `state-data-get` rebuilds it with the reader's own class of that name, so the methods that run
  are the reader's, in the reader's environment.

  ```lisp
  ;; writer
  (defclass Point (init (self x) (set-attr self "x" x) self) (describe (self) "the writer's"))
  (state-data-set "p" (Point 1))
  ;; reader, another program
  (defclass Point (describe (self) "the reader's"))
  (send (state-data-get "p") "describe")      ;; => "the reader's"
  (get-attr (state-data-get "p") "x")         ;; => 1
  ;; a reader with no Point
  (state-data-get "p")                        ;; => {"__class__": ("Point"), "x": 1}
  ```

  - **What is stored.** An instance is known by its shape: a dict whose first key is
    `__class__`, holding a dict whose first key is `__name__` and which is not a built-in class,
    as `defclass` and the exception constructors build them. Its fields are copied as any dict's
    are, and its `__class__` becomes a class dict of names only: `{"__name__": "Point",
    "__super__": {"__name__": "Base"}}` down the chain, ending at the root or at a built-in class
    (shared, as above). One such dict per class per stored value, so a list of a thousand
    Points stores one. Methods, the `init` and `finalize` natives and class-level fields
    (`set-attr` on a class dict) are not stored. The stored value is plain data, so the node's
    other readers (the `?data` URI channel, `state-json`, Python) see nested dicts. Plain data
    of exactly an instance's shape (`(json-parse "{\"__class__\": {\"__name__\": \"P\"}}")`) is
    stored as an instance of `P` too. A class whose name is not a string, whose `__super__` is a
    dict that is not a class, or whose chain loops (only `set-attr` can make the last two), is
    refused: `state-data-set: cannot store an object instance`. Any other dict holding a `__class__` key is data.
  - **Where the reader's class is found (DI-1).** The name is looked up as the reader would
    resolve it where it calls `state-data-get`: from the calling frame's environment, through
    its scopes (a class defined inside a function is found there and shadows the program's
    own; the built-in exception classes are found too). A call with no frame (one a host makes)
    looks in the process's global environment. The lookup runs in the reader's own steps, on
    its thread (a process with data work in flight cannot move to another group), once per
    chain of names per read.
  - **Which class matches (DI-2).** The reader's class of the most-derived name is used only
    when its whole chain of names is the stored one, the rule `catch` and `isinstance` use after
    a snapshot (docs/STATE_EXEC_EXCEPTIONS.md 2.7). A `Point` with another parent, or with a
    parent the writer's lacked, is no match. Two writer classes with one chain of names are one
    class to every reader.
  - **No class (DI-4).** A reader with no matching class gets a plain dict: the fields in their
    stored order, `"__class__"` the chain of names as a list of strings. It is data: stored
    again, it stays a dict, even for a reader that has the class.
  - **No code runs (DI-5).** The rebuilt instance is the reader's class and the stored fields;
    neither the constructor nor `init` is called, so a read has no side effects, as before.
  - **Every instance is rebuilt (DI-6).** `state-data-get` rebuilds any instance it reads,
    including one with a real class a host put on the node without `state-data-set`'s copy. A
    built-in exception's instance keeps its shared class.
  - **Exceptions (DI-7).** A user exception class's instance is stored like any instance, and
    so is a built-in exception whose `cause` is one. A reader with the class raises it and
    catches it by its built-in ancestor; a reader without gets the plain dict.
  - **Only the data channel (DI-7).** `spawn-isolated`'s `args` still refuse an instance
    (`spawn-isolated: cannot store an object instance`): they are bound before the child's script
    defines its classes. Async arguments and results are unchanged.
- **Cost.** The copy is deep-data work charged to the writer, one data node per element
  ([Sliced work](#sliced-work)). With `data.step_nodes` at 0 (a bare scheduler's default) it runs
  in the call's step. On the hosts (1024: the app's scheduler, pycvc's `Exec`, Ariadne) it takes
  about one data step per 1024 nodes visited, a container's end counting as one, so a small value
  takes none, but a deeply nested one (600 nested one-element lists) can take one. Where the
  scheduler slices deep data (`data.step_nodes` above 0), freeing the value the node held before
  goes through the release backlog and is charged to the writer too; a bare scheduler frees it
  unmetered.

`state-data-get`'s copy shares the built-in class dicts in the same way (so do the copies of an
async function's arguments): a read-back exception's `__class__` is the shared, read-only class,
and `set-attr` on it raises `TypeError`. Those copies no longer copy the class dicts, so they
count fewer data nodes than before, and on the hosts can take a data step fewer where a copy
crossed a 1024-node boundary.

#### Atomic single-node updates

Four natives read and write one node in one step, under one hold of the node's mutex. No other
writer can land between the read and the write: not another process, not another thread, not
the host.

```lisp
(state-incr "stats.hits")              ;; => 1, then 2, ...: the new number
(state-incr "stats.load" 0.5)          ;; a float delta makes a float
(state-fetch-incr "stats.hits")        ;; => the number before: @stats.hits++ calls it
(state-cas "jobs.j7.owner" nil "me")   ;; => #t when it was absent or "", and is now "me"
(state-cas "jobs.j7.owner" "me" nil)   ;; => #t: released, so it can be claimed again
(state-swap "config.mode" "fast")      ;; => the value it replaced (nil when absent or "")
```

- **Paths and links.** Each resolves its path under the program's chroot, and through a
  transparent link exactly as `state-get` reads it. A writable transparent link writes its
  target. A transparent link that isn't writable raises the read-only error (a `NativeError`
  whose `native_type` names `read_only_error`) instead of writing the link node as `state-set`
  would. So a compare and its write always see the same node. A read-only node raises the same
  error.
- **Absent nodes.** An absent node is made when the native writes: `state-swap`, `state-incr` and
  `state-fetch-incr` always, and `state-cas` only when its `expected` is `nil`.
- **`nil`.** A `nil` `expected` matches a node that is absent or `""`. A `nil` new value stores
  `""`. Other scalars are compared and stored as `state-set` stores them (`10` as `"10"`). A list
  or dict is a `TypeError`.
- **Types.** A typed node keeps its type when the new text is that type's stored form, so an
  `int` counter stays an `int` after `state-incr`; otherwise it becomes text. A bool is compared
  and stored in the form the node's type keeps it in, as `<-` writes it: `#t` is `1` on a bool
  node, so `(state-swap "ui.dark" #t)` keeps a bool node a bool and `(state-cas "ui.dark" #f #t)`
  matches its `0`. On a text node a bool is `"true"` or `"false"`, as `state-set` stores it.
- **`state-incr` and `state-fetch-incr`.** `state-fetch-incr` is `state-incr` returning the number
  the node held before (0 for an absent or empty node): `@path++` calls it, and `++@path`
  `state-incr`. Each reads the node's text as a DSL number (the parser's rules: the whole text
  an integer, else a float). An absent or empty node is 0. Anything else is a `ValueError`, and
  the node is left as it was. An int plus an int (the default delta is 1) stays an int, and an
  overflow is an `ArithmeticError`. Otherwise the sum is a float, stored in its shortest
  round-trip form: `1000000` plus `0.5` stores `"1000000.5"`, not six digits.
- **Signals.** A write that changes the value fires watches and `valueChanged` once. A
  compare-and-set or swap whose new value equals the old one succeeds without writing, and fires
  nothing.

**Which tool.** One node: these three. Several nodes that must change together, or a section
that spans a park: `with-lock` (docs/STATE_EXEC_LOCKS.md). A queue between programs: channels.

### State Expiry

```lisp
;; Expire a node 60 seconds from now
(state-expire "myapp.session.abc" 60)

;; Expire at an absolute ISO 8601 time
(state-expire-at "myapp.session.abc" "2026-01-01T00:00:00Z")

;; Query expiry status
(state-has-expiry "myapp.session.abc")   ;; => true
(state-is-expired "myapp.session.abc")   ;; => false (not yet)

;; Clear expiry
(state-clear-expiry "myapp.session.abc")

;; Sweep all expired nodes under a path (returns count removed)
(state-sweep-expired "myapp.session")
```

An expired node stays in the tree, and `state-is-expired` says so, until a sweep removes it:
`state-sweep-expired` (with no path, everything under the program's root), or the host's own
`sweepExpired()`. `state-delete` sweeps nothing: it removes only its own node.

---

## 6. Inter-Process Messaging

Processes communicate through the shared state tree using `msg-send`.
A process sends a message to a state tree path, and the state tree's
message bus delivers it to any subscribers on that path.

### Sending Messages (DSL)

```lisp
;; Send a plain-text message to a state tree path
(msg-send "myapp.events.updates" "hello from process 1")

;; Send with an explicit content type
(msg-send "myapp.events.data" "{\"key\": \"value\"}" "application/json")

;; Send any value that is data: an int, a float, a symbol, a list, a dict, nested as deep as 64
(msg-send "myapp.events.count" 42)
(msg-send "myapp.events.batch" (list 1 2.5 (quote done) (dict "name" "a" "tags" (list "x" "y"))))

;; msg-send returns a dict: {status: "delivered", path: "myapp.events.updates"}
```

**What `msg-send` can send.** Any value that is data: nil, a bool, an int, a float, a string,
bytes, a symbol, and lists and dicts of them. A receiver gets the value with its type (below). How
it goes on the state tree's message bus depends on the type:

| Payload | On the state bus | Default content type |
|---|---|---|
| a string | the text (`state_message::string_value`) | `text/plain` |
| bytes | the bytes (`state_message::bytes`) | `application/octet-stream` |
| anything else | its CBOR in `bytes` ([`value_cbor.h`](../inc/cvc/state/state_exec/value_cbor.h), symbols as themselves: tag 39) | `application/cbor` |

The bus's wire frame stays the protobuf `Message` of `proto/state_transport.proto`; only its
`bytes_payload` holds CBOR. A content type given as the third argument replaces the default, but a
value sent as CBOR must keep a type that says so: `application/cbor` or one ending in `+cbor`
(`application/x-scores+cbor`), else `msg-send` raises a `ValueError` and sends nothing.

A closure, a native function, a generator or a host object is not data: `msg-send` raises a
`TypeError` that names it, with "(nested in a list)" or "(nested in a dict)" when it sits inside
one, and sends nothing. A list or dict nested deeper than 64 levels, or one that holds itself, is a
`ValueError`.

**A receiver gets a copy.** A list or dict a receiver gets is the one its CBOR decodes to, not the
sender's: changing either afterwards does not change the other, whichever execution group each runs
in. A string, bytes and the other values cannot be changed in place, so they are not copied.

**What `msg-send` returns.** `{status, path}`, where `status` is the state tree's side of the send
(`sendMessage`, the cluster message bus): `"delivered"` when a cluster shard is attached and took
it, else `"error"`. Most hosts attach no shard (only `arisrv` and the distributed state session do),
so there `status` is `"error"` although the scheduler delivered the message to its waiters or queued
it: `status` alone says nothing about the scheduler. The scheduler's one failure is threaded
execution's S2b's: when the channel's home is another execution group (STATE_EXEC_THREADED.md 4.6)
and its ingress is full (`state_exec.groups.ingress_cap`, 65536 posts and sends not yet drained by
default), the message is refused and `msg-send` returns `{status: "error", path, reason: "ingress
full"}`. Only that result has a `reason`.

### Producer-Consumer Pattern

**Producer process:**
```lisp
(begin
  (set i 0)
  (while (< i 10)
    (begin
      (state-set (str-concat "queue.item." (str i)) (str (* i i)))
      (msg-send "queue.notify" (str i))
      (set i (+ i 1))))
  "producer-done")
```

**Consumer process:**
```lisp
(begin
  ;; Poll for items (cooperative check)
  (set count 0)
  (while (< count 10)
    (if (state-exists (str-concat "queue.item." (str count)))
      (begin
        (set val (state-get (str-concat "queue.item." (str count))))
        (state-set (str-concat "consumed." (str count)) val)
        (set count (+ count 1)))
      nil))
  count)
```

### Running Multiple Communicating Processes (C++)

```cpp
scheduler sched;
cvc::app app_ctx;
auto& root = cvc::state::instance(app_ctx);

// Submit producer and consumer
int producer = sched.execute(std::string(R"(
    (begin
      (state-set "shared.data" "42")
      "wrote")
)"));

int consumer = sched.execute(std::string(R"(
    (begin
      (state-get "shared.data"))
)"));

// Both run cooperatively in the same scheduler
auto results = sched.run();
```

Note: For processes to share state, they must be connected to the
same `cvc::state` root and use `register_intrinsics()` with a context
pointing to that root.

### Host Receiving DSL Output (Print Pattern)

A C++ host can capture DSL program output by subscribing to a path prefix
on the message bus. This is the idiomatic way to implement "print"
statements in the DSL — the program sends messages and the host collects
them.

**C++ host setup:**
```cpp
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/scheduler.h>

cvc::app app_ctx;
auto& root = cvc::state::instance(app_ctx);

// Create and attach a shard (enables msg-send routing)
cvc::state_cluster_shard shard(app_ctx, "my-cluster", "my-node");
shard.attach();

// Subscribe to all "console.*" messages
std::vector<std::string> output;
auto sub = shard.message_bus().subscribe("console",
    [&](const cvc::state_message& m) {
        output.push_back(m.string_value);
    });

// Run a DSL program that "prints"
scheduler sched;
sched.execute(std::string(R"(
    (begin
      (msg-send "console.stdout" "Hello from DSL!")
      (msg-send "console.stdout" "Computing...")
      (msg-send "console.stdout" (str-concat "Result: " (str (* 6 7))))
      (msg-send "console.stderr" "Warning: example only"))
)"));
sched.run();

// output now contains: ["Hello from DSL!", "Computing...",
//                       "Result: 42", "Warning: example only"]

shard.message_bus().unsubscribe(sub);
shard.detach();
```

Key points:
- `subscribe(prefix, callback)` matches any path starting with that prefix
  (dot-segment boundary matching, so "console" matches "console.stdout"
  and "console.stderr" but not "consolex")
- Each `msg-send` from DSL generates a unique message ID automatically
- The callback fires synchronously inside `admit()` — keep it fast
- Unsubscribe when done to avoid dangling references
- A message whose `content_type` is `application/cbor` (or ends in `+cbor`) holds a DSL value that
  was neither a string nor bytes. Read it back with `decode_cbor`, symbols on:

  ```cpp
  #include <cvc/state/state_exec/value_cbor.h>
  namespace se = cvc::state_exec;
  const std::string wire(m.bytes.begin(), m.bytes.end());
  se::value_t v = se::decode_cbor(wire, se::cbor_options{nullptr, /*symbols=*/true});
  ```

  The state bus hands messages to C++ subscribers like this one only; no DSL `msg-recv` reads it.

### Receiving Messages (DSL)

`msg-recv` suspends the calling process until a message arrives on the
specified path.  If a message is already queued, it returns immediately.

```lisp
;; Block until a message arrives on "events.data"
(set msg (msg-recv "events.data"))

;; msg is a dict — extract the payload
(get-attr msg "payload")
```

The message is the envelope `{status, path, content_type, payload}`. `payload` is the value sent,
with its type: a string, bytes, an int, a float, a symbol, a list or a dict. A list or dict is a
copy (see [Sending Messages](#sending-messages-dsl)). `content_type` is the one the send gave or
defaulted to; for a value other than a string or bytes it says how the value crossed the state bus
(`application/cbor`), not what the receiver has to decode: the payload is already the value.

Resolution order when `msg-recv` is called:
1. **Inbox** — if the process has buffered messages, pops the front one
2. **Pending queue** — if the scheduler has a pre-delivered message for the path, returns it
3. **Suspend** — otherwise the process enters `waiting` status until a message is delivered

On a channel whose home is another execution group (threaded execution's S2b,
[Messages and control across groups](#messages-and-control-across-groups)) the pending queue is the
home's: the process suspends and subscribes there, and the home answers with its queue's front or
the next message sent; `msg-pending` on such a channel gives the count the home last published
(threaded execution's S2c), at most one of the home's pumps stale.

### Checking for Pending Messages

`msg-pending` returns the number of queued messages for a path without
blocking:

```lisp
;; Non-blocking check
(if (> (msg-pending "events.data") 0)
    (set msg (msg-recv "events.data"))
    (print "no messages yet"))
```

### A Channel's End, Capacity and Full Policy

A channel keeps no state of its own until a host declares a policy for it
(`scheduler_base::declare_channel`, which an Ariadne document's `channels:` entry with `capacity:`
or `full:` does) or a program closes it. Until then it keeps 1024 messages and drops one past
that, as before. The rules are in
[`channel_flow.h`](../inc/cvc/state/state_exec/channel_flow.h) and
[ARIADNE_SPEC.md](ARIADNE_SPEC.md) §11.6; in short:

```lisp
;; A producer ends its channel; receivers drain it, then msg-recv gives nil.
(msg-send "jobs" "last")
(msg-close "jobs")                       ; #t: it was open
(msg-recv "jobs")                        ; the envelope of "last"
(msg-recv "jobs")                        ; nil: done and drained

;; Any other code makes the drained receive raise, with the code and reason.
(msg-close "feed" "gone" "the upstream left")
(try (msg-recv "feed")
  (catch (RuntimeError e) (get-attr e "code")))  ; "gone"

;; What a channel holds and has done.
(msg-stats "jobs")  ; {queued bytes capacity unit full declared closed code reason ...}
```

With a policy, a send that finds no room is dropped and counted (`drop`), refused with
`{status "error" reason "full"}` (`refuse`), or waits (`wait`): the sender parks on the key
`<channel>#send`, which `(ps)` shows as `send <channel>`, until a receive makes room or the
channel closes. A process with `max_time` waits at most what is left of it, then it is killed
`time_limit_exceeded`, as the cap kills one between steps: its await frame throws
`wait_time_limit_exceeded` (an `evaluation_timeout`, so no `try` catches it). Both schedulers do this: `cvc exec` and the coordinator's `scheduler`, and
`async_scheduler`. Neither a snapshot nor a migration carries channel state yet, so both refuse a
process that has some (`move_refusal::channel_flow`, `scheduler::channel_move_refusal`).

A policy's `copies` (`channel_flow_policy::copies`, an Ariadne `tee:`) are the scheduler keys that
each get a copy of every message the channel takes: one `detail::copy_envelope` per copy, one hop
(a copy is delivered without its target's own copies), made when the channel queues or hands over
the message and when a parked sender is admitted. Declare the targets' own policies before the
channel's: a full `wait` target in the same scheduler (or exec group) paces the channel, so
`check_send` parks the sender until the channel and each such target have room, and a receive or a
close on any of them re-runs admission, oldest parked sender first across the channel and the
targets it paces (`channel_table::entry::pacing`, `parked::seq`). The table remembers which
channels copy into a target (`note_copier`, `copiers_of`), wherever the target is homed, so a
target's state that is released and made again, or a target whose key is homed here since (a
document placed back in this group), still paces them, with no walk over the other keys. Every
other full target drops its copy and counts it. A target homed in another exec group gets its copy
as a routed send (`route_entry::copy`) and never paces while it is homed there. `declare_channel` refuses more than `kMaxChannelCopies`, a
copy to the channel itself or a `#` key (`detail::copies_refusal`); a host checks a target against
its own rules first, once, in the declaring scope (`copy_target_refusal`), and the scheduler never
checks a copy against the sender's.

### stdin, stdout and stderr (a Process's Binding)

A process may carry a **stdio binding** (`process::stdio`, `execute_options::stdio`;
[`stdio_binding.h`](../inc/cvc/state/state_exec/stdio_binding.h)). Null, the default, is today's
path: `print` writes to stdout, `eprint` to stderr, `(read-line)` gives nil, and the names
`stdin`, `stdout` and `stderr` are ordinary channels. A binding points each name at a scheduler
key (a channel slot), at `null`, or leaves it on today's path (a host slot). Through a channel
slot `print` sends its line, newline included, as one `text/plain` envelope; `eprint` to
`stderr`'s; `read-line` receives on `stdin`'s and gives the payload without its line end (a
trailing `\n`, and a `\r` before it: `detail::strip_line_end`, on the parked path too through
`await_request::line`), where `msg-recv` gives the exact bytes; and the `msg-*` verbs resolve
the name to the key before the chroot. `stdout` and `stderr` are send-only and
`stdin` receive-only through a bound name. `spawn`, `spawn-isolated`, `fork` and `restore` copy
the caller's binding;
`(spawn-opts opts script)` and `(spawn-isolated-opts opts script)` override it per name; `(stdio)`
gives it as a dict ([ARIADNE_SPEC.md](ARIADNE_SPEC.md) §11.6).

```lisp
(spawn-opts (dict "stdio" (dict "stdout" "out")) "(print 1 2)")
(get-attr (msg-recv "out") "payload")   ; "1 2\n"
```

A host gives its programs stdio with a `stdio_pump`
([`stdio_pump.h`](../inc/cvc/state/state_exec/stdio_pump.h)) over three keys it owns: it sets
`pump.binding()` on the processes it starts, and between slices, on the scheduler's thread, feeds
what it has read (`feed`, which never posts into a full stdin, so nothing is dropped), ends
stdin at its input's end (`end_stdin`), and drains stdout and stderr up to its writer's room
(`drain`), each pop admitting a parked `print`. The keys get design 6.4's policies at a program's
first use of each name, not before: stdin and stdout `wait`, stderr `drop`, 64 KiB each. A slow
consumer leaves stdout full and `print` waits; a consumer that leaves (`close_out(stdout, "gone")`)
makes the next `print` raise. `stdin_used()` says when a program has asked for input, so an edge
reads none it wasn't asked for.

The OS half is a `stdio_edge` ([`stdio_edge.h`](../inc/cvc/state/state_exec/stdio_edge.h)): a
reader thread on fd 0, started only once a program uses stdin and reading at most 64 KiB ahead,
and one writer thread for fds 1 and 2, each with a 64 KiB queue. stdin arrives as lines, each
with its `\n` and cut at 64 KiB, or with `stdin_bytes` as bytes chunks of at most 64 KiB. Toward
a terminal the writer escapes C0 and C1 controls (S3) unless `raw`, carrying a CR and a cut UTF-8
sequence between messages; toward a pipe or a file bytes pass unchanged, LF staying LF on
Windows. A write that fails (EPIPE) marks the output gone, and SIGPIPE is held in the writer's
own mask (on macOS and NetBSD, whose pipe write's SIGPIPE can go to another thread, stdout and
stderr get `F_SETNOSIGPIPE` instead). `run_with_stdio(sched, pump, edge)` runs a sync scheduler with both halves until
nothing is left to run, then writes out what stdout and stderr hold, however long the consumer
takes: the edge's threads wake it with a posted query, so a full buffer costs no idle wait.

```cpp
cvc::state_exec::stdio_edge edge(options);           // fds 0, 1 and 2
cvc::state_exec::stdio_pump pump(sched, {"stdin", "stdout", "stderr"});
opts.stdio = pump.binding();
const int pid = sched.execute(script, opts);
cvc::state_exec::run_with_stdio(sched, pump, edge);  // then edge.write / edge.shutdown
```

Order is kept within one name, not across them: with `2>&1`, an `eprint` can come out before
the `print` made just before it.

A process with a binding can't be snapshotted or migrated yet (`move_refusal::channel_flow`).

### A Script's Command Line (`argv` and `parse-args`)

A host that runs a script as a command gives it its words with
[`script_args.h`](../inc/cvc/ariadne/script_args.h). `publish_script_argv(app, args)` publishes
`args.argv` read-only at `argv`, as a document's are (`@argv` joined by spaces,
`(state-data-get "argv")` the list). `bind_parse_args(app, env, sched, args)` binds
`(parse-args [description] entry...)`, which reads each entry `(name [type] key value ...)` into
the `ArgSpec`s of an `args:` block, checks them with the loader's own rules (`check_arg_name`,
`arg_type_named`, `check_arg_rules` in [`doc_args.h`](../inc/cvc/ariadne/doc_args.h)), parses
`args.argv` with `parse_document_args`, and publishes the values as `publish_document_args`
does, giving them as a dict. On `--help` or words it does not accept, it sets `args.exit` (the
help flag, what is wrong, and the usage `format_document_usage` writes for `args.invocation`),
kills every process on the scheduler, itself last, and gives nil: the host's run ends, and the
host prints the usage and exits 0, or says what is wrong and exits 2. `cvc exec` does this
([CLI_GUIDE.md](CLI_GUIDE.md), "Script Arguments"):

```cpp
cvc::ariadne::ScriptArgs args;
args.invocation = "cvc exec -f " + file;
args.argv.assign(argv + script_args_at, argv + argc);   // the words after -f FILE
cvc::ariadne::publish_script_argv(app, args);
cvc::ariadne::bind_parse_args(app, opts.env, sched, args);
// ... run the script ...
if (args.exit)
  return args.exit->help ? (std::cout << args.exit->usage, 0) : 2;
```

Everything is the `app`'s state tree and the `ScriptArgs` the host owns, so two apps each run a
command line of their own.

### Sleeping

`sleep` suspends the current process for a given number of seconds.
The scheduler automatically wakes it when the duration expires.

```lisp
;; Sleep for half a second
(sleep 0.5)

;; Polling loop with sleep
(while true
  (begin
    (if (> (msg-pending "work.queue") 0)
        (begin
          (set job (msg-recv "work.queue"))
          (process-job job))
        (sleep 0.1))))
```

`sleep` accepts integer or floating-point seconds (must be non-negative).
It returns `true` on success.

### Message-Driven Process Example

A complete receiver that waits for messages and accumulates results:

```lisp
(begin
  (set results (list))
  (set done false)
  (while (not done)
    (begin
      (set m (msg-recv "tasks.input"))
      (set payload (get-attr m "payload"))
      (if (= payload "stop")
          (set done true)
          (set results (append results payload)))))
  results)
```

### Results From a Worker Lane (`cvc::async_lane`)

Slow native work must not run inside a process step: the step deadline is
cooperative, so a blocking native function freezes the thread that pumps the
scheduler. For a native function a program calls and waits on, prefer an
async function ([Async Functions](#async-functions-register_async_fn), next):
it parks at the call, raises its errors there, and is charged to the process.
The helpers here post to a channel instead.

`cvc::async_lane` (`cvc/core/async_lane.h`) is a persistent named
worker thread with a FIFO job queue. `launch_lane_task`, `park_on_lane_task`,
`future_lane_task` and `post_lane_task` run a kernel on a lane and post its
value (or `on_error(message)` if it throws) to a channel that a process,
chrooted or not, receives with `msg-recv`. They mirror the compute-pool
helpers in `cvc/core/async_task.h`, but reuse one thread instead of starting
a thread per call, which suits per-frame work such as a simulation tick.

```cpp
#include <cvc/core/async_lane.h>

cvc::async_lane sim_lane("sim");  // declare AFTER what its jobs capture
se::builtins::register_fn(env, "sim-launch", [&](std::span<const se::value_t>) {
  // Runs on the pump thread: returns the unique '#' reply channel "demo#sim.<n>".
  return se::value_t(cvc::launch_lane_task(sim_lane, sched, ictx.root_path, "demo",
                                           [&] { return run_ticks(); }, on_err));
});
sched.execute("(while t (apply-sim (msg-recv (sim-launch))))", opts);

// Every frame, on the thread that owns the scheduler:
cvc::pump_exec_frame(sched, {&sim_lane});
```

- Post to `#` channels. A `#` channel is the same key inside and outside a
  chroot, and channel policy never refuses it.
- Every task posts exactly one value, even when the kernel throws, the
  `on_error` builder throws, or the lane has been stopped.
- `stop()` (also called by the destructor) runs every queued job, then joins.
- On Emscripten without `-pthread`, lanes run their jobs on the pump thread
  inside `pump_exec_frame` (`lane_mode::deferred`).

### State-path arguments (`mark_path_args`)

A native whose argument is a state path declares it, so `@a.b` or `(ref seg ...)` written there
passes the path `"a.b"` instead of reading the node, and the node need not exist
([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#state-references)). Bit `i` of the mask marks
argument `i`; `se::kLastPathArg` marks the last argument, whatever the count (a `-start` target):

```cpp
se::builtins::register_fn(env, "sim.load", [&](std::span<const se::value_t> args) -> se::value_t {
  const std::string &path = std::get<std::string>(args[0].v);  // "scenes.a" for (sim.load @scenes.a)
  return se::value_t(load_scene(path));
});
se::builtins::mark_path_args(env, "sim.load", 1);  // argument 0 is a state path
// Or when registering: se::with_path_args(fn, 1).
```

- Only what is written directly in the argument changes. A program that wants the node's value
  there passes any other expression: a variable, `(state-ref "a.b")`, `(or @a.b "x")`.
- `register_job_op` marks an op's inputs and its `-start` target itself.
- A wrapper that replaces a bound native keeps its marks:
  `se::with_path_args(wrapper, se::path_args_of(original))`. `exec_group::install`, Ariadne's
  read watch and the server document's client-writer gate do.
- A lint that reads a path from a program's text uses `se::literal_state_path(arg)`: it reads
  `"a.b"`, `@a.b` and `(ref "a" 3)`, and gives nothing for a computed path.

### Async Functions (`register_async_fn`)

An **async function** is a native function whose work runs on a host
executor, not in the step that called it
(`docs/STATE_EXEC_EXCEPTIONS.md` section 3). From the program's side,
`(volume-blur v 3)` is an ordinary call that takes a while:

1. The call's **marshal step** runs on the scheduler's thread, in the calling
   step, with the arguments, and returns the **kernel**.
2. The kernel runs on an executor thread. The calling process parks at the
   call, and the scheduler goes on stepping every other process.
3. The process resumes at the call with the kernel's value, or the kernel's
   exception raises there.

#### Registering (C++)

`register_async_fn` (`cvc/state/state_exec/async_host.h`) registers `name`, and
`name-async`, which returns a future. The host is the app's
(`app.exec_async_host()`, for `exec_scheduler()`) or one you build; in an Ariadne provider it is
the calling program's, `*ictx.host` ([Ariadne providers](#ariadne-providers)):

```cpp
#include <cvc/state/state_exec/async_host.h>

namespace se = cvc::state_exec;

// (blur v radius): the kernel runs on the app's background task pool.
se::register_async_fn(
    env, app.exec_async_host(), "blur",
    [](std::span<const se::value_t> args) -> se::async_kernel {
      // The scheduler's thread: read the arguments (already private copies).
      se::value_t volume = args[0];
      const int64_t radius = std::get<int64_t>(args[1].v);
      return [volume, radius](se::async_call &call) -> se::value_t {
        // An executor thread: do the work; check for cancellation now and then.
        for (int64_t slab = 0; slab < 64; ++slab) {
          if (call.cancelled())
            throw std::runtime_error("cancelled"); // the result is dropped anyway
          blur_slab(volume, slab, radius);
          call.post(se::value_t(slab)); // progress, to "blur.progress"
        }
        return volume;
      };
    });
```

`async_options` (the last argument) sets:
- `where`: `executor::background()` (the default: the app's kernel pools,
  [The kernel pools](#the-kernel-pools)), `executor::on_lane(name)`, or
  `executor::inline_call()`;
- `priority`: the kernel's place in its pool's queue;
- `io`: an I/O call, whose kernel waits on something outside the program: charged
  its one step and no run time or CPU, and, once the app's exec pool has workers,
  run on the background pool (`background_io`), not `background_cpu`;
- `timeout`: seconds, past which the call raises `TimeoutError`;
- `future_variant`: whether to register `<name>-async` too (the default).

A host without a parking scheduler (`async_host(&sched)` on the sync scheduler,
`async_host(nullptr)` for a bare evaluator) runs every kernel inline, in the
step. The value or exception is the same, and the step blocks.

#### Registering (Python)

```python
host = pycvc.async_host(sched, app)  # or Exec.async_host()

def blur(call, volume, radius):  # with_call: the handle comes first
    for slab in range(64):
        if call.cancelled():
            raise RuntimeError("cancelled")
        blur_slab(volume, slab, radius)
        call.post(slab)
    return volume

# env, host, name, fn, executor, timeout, future_variant, with_call (positional)
pycvc.builtins.register_async_fn(env, host, "blur", blur, "background", None, True, True)
exe.register_async_fn("blur", blur, True)  # an Exec: its own host, background pool
```

The callable runs on an executor thread and takes the GIL for its call; the
wait for the GIL isn't charged. Without `with_call` it gets only the arguments.
Call the handle only from the kernel, on its thread. `executor` is
`"background"`, `"inline"` or `"lane:<name>"`, a lane given to
`host.add_lane(name, pycvc.async_lane(name))`; the host keeps the lane alive.

#### Calling

- `(name args...)` parks and returns the value. It works at any depth: as the
  whole program, inside a `try`, inside a function a native called.
- `(name-async args...)` returns a future at once:
  - `(await f)` parks until it finishes and returns its value or raises;
  - `(await f seconds)` raises `TimeoutError` if it hasn't finished by then,
    and the future can be awaited again;
  - `(await-all (list f1 f2))` returns every value in order, or raises the
    first failure in list order once all have finished;
  - a future never awaited still finishes, and its result is dropped;
  - a future is finished, and charged, once: awaited twice, or by a fork child beside its
    parent, each await gets the same value or error, and the child is charged nothing.
- `is_async_future(v)` (C++ and pycvc) says whether a value is such a future. A future can't
  be stored on the data channel ([The data channel](#the-data-channel)).
- Where a process can't park (Ariadne's reactive lane), the call raises
  `RuntimeError` naming the function.

#### Errors

A kernel that throws raises at the call, with `origin` `"async"` and
`function` set: a C++ exception maps by its type, a Python one becomes a
`PythonError` that keeps it, and a timeout is a `TimeoutError`.

```lisp
(try (blur v 3)
  (catch (MemoryError e) "too big")
  (catch (e) (str (get-attr e "function") ": " (get-attr e "message"))))
```

A result that describes a failure (an HTTP reply with `ok` `#f`) is a value,
not an exception.

#### What a kernel may touch

- **Arguments:** private copies. DSL lists and dicts are copied before the
  marshal step (as deep-data work, charged). A volume or a mesh is given to the
  kernel in an object of its own, which shares the voxels: a write the program
  makes meanwhile goes to a copy, so the kernel reads them as they were passed.
  Any other `data_object` is shared. All of them are read-only.
- **The result:** a fresh value.
- **Never:** the state tree, the evaluator, or a DSL value the program holds.
  Resolve tree paths and channels in the marshal step.

#### Cancellation, progress, teardown

- `call.cancelled()` turns true when the process is killed or reaped
  (including by its budget running out while the call runs), the call times
  out, its owner group is reaped, or the host shuts down. A cancelled call's
  result is dropped.
- A call cancelled before it settled (its process killed or reaped) is
  settled then, with `RuntimeError` `<name>: cancelled: the process that made
  the call ended`, and its kernel's result, if it comes later, is dropped.
  Every way the future is awaited raises it: another process's `await` (a
  fork child, when its parent is killed, is woken to raise it), an
  `await-all`, an `await` made after the cancel, and an await in a generator
  body. Nothing waits for such a call for ever.
- `call.post(value)` sends `value` to `<name>.progress` under the process's
  root, for `msg-recv` or a resident. Nothing waits for it; a full queue drops
  it.
- `host.shutdown()` (also `~app` and `~Exec`) cancels every call in flight and
  waits for its kernel.
- A snapshot records a pending call, but it can't resume: the restored process
  raises `RuntimeError` at the call.

#### Budgets

A call is charged to the process that made it, as if the process had done the
work (`docs/STATE_EXEC_EXCEPTIONS.md` 3.8):

- **Run time** (the kernel's wall time, not its time queued) counts toward the
  first half of `max_time`, and its **CPU time** (its thread's, plus its
  `computePool().parallel_for` chunks') toward the second.
- **Steps:** the CPU time at `limits.async_steps_per_cpu_ms` steps per CPU
  millisecond (default 8000; at least one step per call), against `max_steps`.
  The rate is read live; the first of these that is set wins:
  `execute_options::async_steps_per_cpu_ms`,
  `state_exec.schedulers.<id>.limits.async_steps_per_cpu_ms`,
  `state_exec.defaults.limits.async_steps_per_cpu_ms`.
- **Memory:** the kernel runs under the process's allocation limit. Report
  large allocations with `eval_alloc_check(bytes, who)`; past the limit the call
  raises `MemoryError`.
- At `max_time` or `max_steps` the process is killed, as for a step, and the
  kernel sees `cancelled()`. Each `cancelled()` call also records the thread's
  CPU time; a kernel that never checks is stopped by its run time.
- `process_info` reports `async_calls`, `async_time`, `async_cpu_time` and
  `async_steps`.

A short budget limits what a call can do: at the default rate, 5000 steps are
0.625 ms of CPU. Ariadne's actions run with `ariadne.limits.action_max_steps`
(5000) and `ariadne.limits.action_max_time` (0.1 s), settings at the app's root
(a mounted document gets what its outer document gives it), so a host whose
documents call heavy async verbs raises them (`docs/ARIADNE.md` 2.2).

#### Ariadne verbs

`AppRuntime::register_async_verb(name, work)` makes a host verb an async
function on the calling program's host (the app's, or an isolated document's
group's): `(name)` parks the action while `work` runs on the background task
pool, and returns its string or raises its exception. The overload with a done
channel also posts the result there, to the calling program's group (to the app
scheduler from `init:`, whose own inline host runs the work in the step and
charges it to the script's process), for documents that wait with `msg-recv`.
A verb that needs arguments, progress or cancellation registers with
`register_async_fn` on `*ictx.host` through `register_action_intrinsics(app,
provider, affinity)`, as the nav_compute example does ([Ariadne providers](#ariadne-providers)).
Register every `AppRuntime` verb and function on the host thread, outside a frame,
before `load()` or before the first frame ([Late registrations](#late-registrations)).

---

### Locks (`with-lock`)

`with-lock` runs a section of a program holding a named lock on part of the state tree, so that
several programs that read and write the same nodes don't interleave. The design is
[`STATE_EXEC_LOCKS.md`](STATE_EXEC_LOCKS.md); the exact protocol is
[`STATE_EXEC_LOCKS_PROTOCOL.md`](STATE_EXEC_LOCKS_PROTOCOL.md). Locks are **advisory**: they keep
out other `with-lock` sections, not plain `state-set`s. One node changed alone needs no lock:
`state-incr`, `state-cas` and `state-swap` are atomic ([State Tree Operations](#state-tree-operations-dsl)).

```lisp
(with-lock "inventory"                       ; X on <chroot>.inventory and everything below it
  (state-set "inventory.apples" (- (int (state-get "inventory.apples")) 1)))

(with-lock "inventory" :shared (report))     ; readers share
(with-lock (list "accounts.a" "accounts.b") :timeout 0.5 :as g (transfer))  ; both, or neither
(with-lock "cache" :if-available :else (state-get "cache.v") (refresh))      ; never waits
```

**The form.** `(with-lock KEY option... body...)`, the value of the last body form (nil with no
body). Options come right after `KEY`, in any order:

| Option | Meaning |
|---|---|
| `:exclusive` (the default) / `:shared` | the mode: exclusive excludes every other section on an overlapping key; shared sections share, and exclude only exclusive ones |
| `:timeout SECONDS` | give up after this long (`TimeoutError`); 0 never waits; without it, the context's default (none: wait as long as it takes) |
| `:if-available` | never wait: if the lock is busy, run `:else` instead (nil without one), holding nothing |
| `:else FORM` | with `:if-available` only |
| `:as NAME` | binds NAME in the body to `{key mode generation abandoned}` (nil in `:else`) |

An unknown option, an option given twice (the mode counts once), `:else` without `:if-available`,
an option with no form after it, and `:as` without a symbol are `ValueError`s, raised before
anything is evaluated or locked. `with-lock` is a soft form: it is whatever the name is bound to,
so a program's own `defun`, `defmacro` or `set` of the name replaces it.

**Keys.** A key is a state-tree path, relative to the program's chroot like `state-get`'s:
segments are split on `.` and trimmed, and empty ones are dropped (`" a..b "` is `a.b`). An
empty key, or one with `#`, is a `ValueError`. A key with a leading `/` is app-global, allowed
exactly where a `/` channel is: when the program's channel policy enforces, only a key equal to
or under a declared global, else `PermissionError`. `KEY` may be a list: every key at once, or
none (keys under one another collapse to the outer one). Two keys conflict on segment boundaries:
`a.b` overlaps `a` and `a.b.c`, not `a.bc`. A `KEY` written `@a.b` or `(ref seg ...)`, alone or
as an element of a `(list ...)` `KEY`, is the path it names, not the node's value:
`(with-lock @inventory ...)` is `(with-lock "inventory" ...)`, and the node need not exist.

**Waiting.** Requests are granted in arrival order among those that conflict; non-conflicting
ones pass freely. A section nested in one the program already holds is granted at once when the
outer one covers it (same key or an ancestor, and a mode that allows it), counted, not locked
again. A nested request that would need an upgrade (exclusive under the program's own shared
hold) raises `LockError` with `reason` `"upgrade"`. A program waits only where its process can
park: in a nested evaluator, a generator, or under Ariadne's reactive lane a busy request raises
`LockError` (`"cannot wait here"`, `"generator"`); a context that forbids lock waits (Ariadne's
`init:` lane) treats every busy request as `:timeout 0`. Signal and watch handlers may not take a
lock the program they interrupted holds, or one that conflicts with it (`"handler"`).

**Release.** A section's lock is released when the body ends, however it ends: a value, a
`return`, a `break`, or an exception (before an outer `finally` runs). A kill, a budget running
out, or an uncaught exception ending the process release its locks too; the next exclusive
section on such a key sees `abandoned: #t` through `:as`, once.

**Deadlocks** are detected exactly: the request that would close a cycle of waiting programs
raises `DeadlockError` at once, its `cycle` a list of `{pid key}` (a pid only for a process of
the same scheduler and owner). A `try` around the `with-lock` can catch it and retry.

**Priority inversion.** Under `priority` and `priority_rr` a holder runs at the best of its own
priority and those of the processes it blocks, while it blocks them ([Priorities](#priorities)).

**Reads.** `(locks-held)` lists the program's own holds, outermost first:
`{key mode count generation}`. `(lock-query [prefix])` lists every lock under the prefix (the
program's chroot by default): `{held: [{key mode pids count generation abandoned}], waiting:
[{key mode pid}]}`, showing pids only for processes of the same scheduler and owner.
`(inspect pid)` adds `locks_held` and `waiting_on` (`"lock k"`, `"msg channel"`, `"sleep"`).

**Fork and snapshots.** `(fork)` inside a section raises `LockError` (`"fork"`). A snapshot of a
process that holds a lock is refused, naming its keys; a waiter can be snapshotted, and restored
it asks again, at the back of the queue, with what was left of its timeout. A restore whose
environment has no `with-lock` lock form raises `LockError` (`"restore"`) in the restored
program.

**Hosts: one manager per app.** A scheduler given no manager makes a private one when a program
first locks, unless the host gives it one with `set_lock_manager`. An app has one,
`app::lock_manager()`, and its host schedulers use it: `app::exec_scheduler()` (Ariadne's residents
and actions), Ariadne's `init:` lane, and every pycvc `Exec`. So their `with-lock` keys are one
namespace: a section in any of them excludes an overlapping section in any other, whichever thread
steps it. Ariadne's actions give up after `ariadne.exec.lock_timeout` seconds (1.0) when they name
no `:timeout`, and its `init:` lane never waits ([ARIADNE.md](ARIADNE.md)). pycvc's
`register_intrinsics` keeps the lock form's context alive, and
`intrinsics_context.lock_wait_allowed` / `lock_default_timeout` set the context's rules.

**Single and shared mode.** A manager is called by one thread (`single`: no mutex) or by several,
each operation under the manager's one mutex (`shared`); `lock_manager::options::threading` fixes
it at construction ([STATE_EXEC_LOCKS.md](STATE_EXEC_LOCKS.md) 8.3). A scheduler's private manager
is single. The app's takes its mode from the app tree's `state_exec.locks.threading`:

| Value | The app manager's mode |
|---|---|
| `auto` (the default) | `shared` when the build has threads (`threads_compiled_in`, false only on Emscripten without pthreads) and either `state_exec.threads` is above 0 (a whole number, or `auto` where `std::thread::hardware_concurrency()` is above 1; `CVC_EXEC_THREADS` overrides the tree's), or a host that steps schedulers on threads of its own announced itself (`detail::note_threaded_host()`, which pycvc calls at import), or this app's `exec_pool(pool_options)` asked for threads above 0 before the manager was made (for this app only); else `single` |
| `single` | `single` |
| `shared` | `shared` |

An unknown value is logged and `auto` used. The mode is chosen once, when the manager is made: by
the first of `app::lock_manager()` (which a pycvc `Exec(app)` and pycvc's
`set_lock_manager(app)` call), `app::exec_scheduler()`, an `exec_group` built on the app,
`app::exec_pool()` asking for threads, and an Ariadne init script, each of which makes it. A host
sets the setting before any of those; changing it later changes nothing. `ari` and `arigl` build
`app::exec_scheduler()` while they set up, so their manager is `single` unless pycvc was imported
first. `state_exec.threads` is read here, by `auto`, and again to size the app's pool
([Execution Groups and the Pool](#execution-groups-and-the-pool)). The pool's workers pump only over
a shared manager: an app whose manager is single gets an inline pool, and a log line saying why.
Every group attaches to the app's manager in the manager's own mode. Shared mode adds an
uncontended mutex lock and unlock to each manager operation (STATE_EXEC_LOCKS.md 8.8).

**A scheduler stepped on another thread.** `set_lock_manager(mgr, attach)` (both schedulers)
makes the scheduler's lock home and attaches it to `mgr` at once. `lock_attach{true}` says the
scheduler may be stepped on a thread other than the one the manager's other homes use; a single
manager refuses such a home with `std::logic_error` naming `state_exec.locks.threading`, in every
build. Pass `threaded_host_attach()` (`lock_attach{threads_compiled_in}`) rather than `true`, as
pycvc's `Exec` does, so a build without threads, whose app manager `auto` makes single, never asks.
`app::exec_scheduler()` attaches cross-thread when the app's manager is shared. `set_lock_manager`
also throws `std::logic_error` while a process of the scheduler holds or waits for a lock. A
refused attach changes nothing: the scheduler keeps its home and manager. `has_lock_home()` says
whether a scheduler has its home yet.

```cpp
namespace se = cvc::state_exec;
// Before anything makes the app's manager:
cvc::state::instance(app)("state_exec.locks.threading").value("shared");
se::async_scheduler worker; // stepped on a thread of its own
worker.set_lock_manager(app.lock_manager(), se::threaded_host_attach());
```

**Several threads.** Each scheduler is still stepped by one thread at a time. Several schedulers,
each on its own thread (or several pycvc `Exec`s, each `run()` on its own Python thread, or the
groups the app's pool pumps), share the app's shared-mode manager: a request is granted or queued
under its mutex, in one FIFO across every scheduler.

**Grants across threads.** A release on one thread may grant a waiter of a scheduler on another.
The grant is made at once, under the manager's mutex, and the key is the waiter's from then on.
The waiter's scheduler learns of it from a wake posted to its lock port, which it applies between
steps ([STATE_EXEC_LOCKS_PROTOCOL.md](STATE_EXEC_LOCKS_PROTOCOL.md) 2.3, 4.14, 5.9). So the waiter
resumes at its scheduler's next step boundary after the post. The waits end on a post:
`async_scheduler::wait_for_work` returns, and the next `drain_ingress()` applies the post first; a
sync `run()` waiting with nothing ready steps again. A sync `run(N)` bounded by steps and left with
only waiters and no timer returns at once, as with only message waiters, and the next `run()`
applies the wake (STATE_EXEC_LOCKS.md 6.1). A scheduler nobody steps keeps its granted waiter
parked, and the key held, until it is stepped again: for a pycvc `Exec`, its next `run()`. Priority
relevels for a holder on another scheduler travel the same way. A handoff between threads thus
costs the release, the post, and the other thread's wake, drain and resume steps; the bench's
`lock.cross_thread` measures it ([STATE_EXEC_BENCH.md](STATE_EXEC_BENCH.md)).

**Deadlocks across threads** are found as on one scheduler: the check runs under the manager's
mutex over every scheduler's holds and waiters, so the request that closes a cycle across `Exec`s
or schedulers on different threads raises `DeadlockError` when it blocks. Its `cycle` shows the
pids of another scheduler's processes as `nil`, since pids repeat across schedulers. Which request
closes the cycle, and so raises, depends on the order in which the threads reach the manager.

**Keep hot keys in one thread.** Every lock operation of every thread takes the manager's one
mutex. Sections on keys of their own run in parallel (disjoint keys share only the mutex and their
common ancestors' counts); sections on one key run one at a time, and on several threads each
handoff adds a post and a wake. So keep a hot key's sections in one scheduler (one `Exec`), and give
each thread keys of its own. `lock_manager::stats()` counts the `posts` and, in shared mode,
`mutex_waits` and `mutex_wait_ns`: the operations that found the mutex held, and the time they
waited for it.

## 7. Resource Limits & Policies

### Per-Process Limits

Set via `execute_options` at submission time or adjusted at runtime:

```cpp
execute_options opts;
opts.max_steps         = 10000;     // evaluator steps
opts.max_time          = 5.0;       // wall time in seconds
opts.max_memory        = 1048576;   // bytes: state-tree writes + the measured heap share
opts.max_messages      = 100;       // outbound msg-send calls
opts.max_message_bytes = 65536;     // total outbound payload bytes
```

When a limit is exceeded, the process is killed (status becomes `killed`). The async scheduler
keeps the reason as its exit error: `max_steps_exceeded`, `time_limit_exceeded`,
`memory_limit_exceeded`, and so on.

`max_time` is checked between steps, and inside a step by the step's deadline. A long loop
inside one native call polls that deadline with `eval_deadline_check()`, which throws
`evaluation_timeout`. Examples are an unsliced data job, a generator body that never yields, and
a stdlib materializer. Either way the process is killed with `time_limit_exceeded`. On the sync
scheduler, a deadline armed outside it (its caller's) propagates out of `run()` instead.

Outside a scheduler, every evaluator's timeout arms the same deadline. A loop inside a step
throws `evaluation_timeout` (in pycvc, `pycvc.evaluation_timeout`), as the evaluator's own
check between steps does. An Ariadne predicate reports either one as the eval budget's time cap.

### A child's caps

A child has each of its parent's caps as its own, whichever of `spawn`, `spawn-isolated` and
`fork` made it: `max_steps`, `max_time`, `max_step_time`, `max_memory`, `max_messages` and
`max_message_bytes`, and the rate its async calls are charged at (`async_steps_per_cpu_ms`,
docs/STATE_EXEC_EXCEPTIONS.md 3.8), which a lower rate would stretch `max_steps` by. So a program
can't leave its caps by spawning. Under `cvc exec --max-steps 5000`, a child that loops is killed
at its own 5000th step, with `max_steps_exceeded`.

- **Its own counts.** Each cap bounds what the child uses, counted from nothing: its steps, its
  running time, its memory, its messages. It is not what is left of the parent's.
- **Never more than the parent's.** Neither spawn takes a cap as an argument (their name and
  priority are all a program gives), and a host's spawn context gives only an environment and a
  context. A parent with no cap gives none.
- **Across groups.** A `spawn-isolated` child that a spawn set places in another group carries
  its caps there in its options (docs/STATE_EXEC_THREADED.md 4.15), and that group holds it to
  them.
- **Whose caps.** The caps of the process that is stepping when it spawns. A host's own spawn,
  with no process stepping, takes those of its context's process, which a host's placeholder
  process doesn't have.
- **From the tree.** `max_alloc_bytes` and `limits.heap_check_steps` are the tree's settings when
  the child is submitted, as for any process (a forked child copies its parent's).
- **The sync scheduler** ignores `max_step_time`, so its processes have none to pass on.

The caps bound each process, not a family. A child's caps are as large as its parent's, so a
program can use its caps once more for every child it spawns, and each child can spawn again. Only
the frame account a plain spawn shares (section 4) bounds them together, a frame at a time, on the
async scheduler; a `spawn-isolated` child has none. Nothing yet bounds the total that a process and
its descendants use, or how many children a process makes. The cluster's resource policy clamps
a process's caps when the coordinator takes it (below); a child that inherits them is within
the policy's per-process bounds, but `max_processes` counts only what the coordinator submitted.

### Memory: state-tree writes and the measured heap

`max_memory` covers two things:
- what the process wrote to the state tree, counted by the scheduler's `memory_tracker`;
- its share of the values it holds in memory (lists, dicts, strings, closures, environments),
  measured by walking what it can reach (`heap.h`).

A value can be shared between processes. A broadcast message is one dict held by every
receiver, and a forked child shares its parent's lists. So a process pays its **share** of each
node it reaches: the node's size × (its references ÷ the node's owner count), and a node passes
its share on to the nodes it holds. Summed over all holders, a node's shares come to its size: a
1 MB message held by 50 residents costs each about 20 KB, and as holders drop it, those left pay
more at their next measurement.

A measurement is the process's own deep-data work, run a slice per step like other data work
(`data.step_nodes`) and counted against its steps and time. One starts after a step when any of
these holds:

- natives have reported allocating 64 KiB, or half the last measurement if that is more, since
  the last one (the functions with an allocation check, §11, plus copies like `cons` and
  `slice`, and the jobs of calls left waiting on the evaluator);
- what they reported could cross the remaining budget;
- `limits.heap_check_steps` steps have passed (default 4096; `0` = only the two above).

A measurement can start while the process waits on other deep-data work, such as a call the
evaluator makes for a native function: it runs first, and the work goes on after it. It counts
that work too, with what the work's jobs hold (a waiting call's function and arguments, the
values `collect` has gathered). So a process that never stops waiting, like a class whose `init`
constructs again, is still held to `max_memory`.

The kill decision always uses an actual measurement, never the reported bytes, so temporaries a
program drops don't count. Only a process with `max_memory > 0` is measured.
`process_info::heap_memory` and `heap_measurements` report the last measurement. The per-step
allocation limit (§11) takes what is left after state-tree writes and the measured heap.

### Reference cycles

Values are reference counted, and reference counting can't free a cycle. These all leaked their
whole scope, with everything in it, before the collector existed:
- a closure bound in the scope it captured: every `defun`, `(set f (lambda …))`, a `let`-local
  recursive lambda;
- a class, whose methods capture the scope the class is bound in;
- a container that holds itself, as after `(append l l)`.

`collect_cycles()` (`heap.h`) finds the cycles nothing outside them holds, the way CPython does:
- It tracks the environments that closures, generators and class methods capture, and the
  containers changed in place to hold another container (`append`, `set-nth`, `set-attr`). Only
  those can close a cycle.
- It counts the references these objects (and everything they reach) make to each other. Anything
  with more owners than that is held from outside: by a live process, a host (pycvc's `Exec`, an
  Ariadne action context), or anything else. Such an object stays, along with everything it
  reaches.
- What is left is garbage. Clearing it lets it free.

Both schedulers collect between steps once a registry has tracked as many new objects as
survived the last collection, and at least an eighth as many as it walked (at least 256). That
keeps a collection's cost proportional to what was tracked since the last one. They also collect at
most a second after a process ended, and a run that leaves nothing runnable collects when one is
due. A finished process also releases its evaluation state right away (`process::release_state`;
result, error and statistics stay), so what it leaked can be collected before the process is
reaped.

Tracked objects live in a **cycle registry** (`cycle_registry`, `heap.h`), the one in the
`exec_context` the work runs in. A scheduler given one (`set_cycle_registry`) has it in its
evaluation context, whichever thread drives it, and collects it: each execution group, the app's
scheduler and each pycvc `Exec` own one, and collect and free it after their scheduler and
environments are gone. A bare evaluator or a bare scheduler tracks into a registry of its own (its
evaluator's, `evaluator.context().registry`), made at its first use and collected and freed with
it. Nothing is kept per thread: what a host still holds when a registry goes is no longer tracked,
so a host that keeps a program's function past its registry breaks any cycle it is in itself. A
host that keeps an environment past the evaluator or scheduler running programs in it gives that
one a registry of the host's (`set_cycle_registry`) that outlives the environment, as pycvc's
`Exec` does, or lets go of the environment first: a registry's last collection, as it goes, frees
only what nothing else holds then. (An evaluator's own registry goes after the evaluator has let
go of its global environment, so a bare evaluator's cycles go with it.)
`collect_cycles`, `tracked_objects`, `cycle_collection_due` and `note_process_exit` take the
registry (`tracked_objects(*sched.registry())`); `collect_cycles(ctx)` collects a context's, and
does nothing inside a step. From Python, `Exec.collect_cycles()` and `Exec.tracked_objects()` act
on an `Exec`'s registry, and a bare `stackless_evaluator`'s `collect_cycles()` and
`tracked_objects()` on its own. A host that runs evaluators without a scheduler for long calls
`collect_cycles(*ev.context().registry)` itself, between steps.

A process moved to another group (S3a, [Moving a process between
groups](#moving-a-process-between-groups)) takes its tracked objects along: the source takes their
entries out of its registry once the isolation walk has found them (`take_tracking`), and the
target tracks them in its own as it adopts the process (`retrack`); a move the target refused
tracks them in the source again. A registry has no lock, so each side touches only its own, on its
own thread.

### Cluster-Level Resource Policy

A `resource_policy` defines cluster-wide constraints that apply to all
processes submitted through an `exec_coordinator`:

```cpp
#include <cvc/state/state_exec/resource_policy.h>

resource_policy policy;
policy.max_processes     = 50;       // cluster-wide process cap
policy.max_total_memory  = 100 * 1024 * 1024;  // 100 MB total

// Per-process bounds (enforced at submission time)
policy.max_time_min     = 0.1;   policy.max_time_max     = 60.0;
policy.max_memory_min   = 1024;  policy.max_memory_max   = 10485760;
policy.max_steps_min    = 100;   policy.max_steps_max    = 1000000;
policy.max_messages_min = 1;     policy.max_messages_max = 1000;

// Defaults applied when the submitter doesn't specify
policy.max_time_default    = 30.0;
policy.max_memory_default  = 1048576;
policy.max_steps_default   = 100000;
policy.max_messages_default = 500;

// Enforcement mode
policy.enforce = resource_policy::mode::clamp;   // clamp values to range
// policy.enforce = resource_policy::mode::strict;  // reject out-of-range
// policy.enforce = resource_policy::mode::warn;     // warn and allow

coordinator.set_resource_policy(policy);
```

### Validating Limits

```cpp
process_limits requested{
    .max_steps = 999999,
    .max_time  = 120.0,  // exceeds max
    .max_memory = 512,
    .max_messages = 50
};
auto validated = validate_limits(policy, requested);
// validated.max_time is clamped to 60.0
```

### Scheduler Settings via the State Tree

Scheduler configuration can be loaded from the state tree, allowing
runtime adjustment without recompilation.  Settings are resolved in
order: per-scheduler override → global default → hardcoded fallback.

```cpp
scheduler sched;
sched.set_watch_root(&root);   // point to the state tree root
sched.set_id("worker-1");      // scheduler identity
sched.load_settings();         // read and apply settings
```

`set_watch_root(root)` is a host call, made before or between runs on the scheduler's thread:
the app (for `app::exec_scheduler()`), pycvc's `Exec` and the CLI make it, and keep the root
alive. `watch_root()` returns it. A chrooted program's `state-watch` keeps its own root and
leaves this one alone. An unchrooted one, from its step, sets it only when the scheduler has
none, with `set_watch_root(root, pin)`: the scheduler keeps the pin, which holds the root and its
ancestors, until the watch root changes again ([How the Schedulers Pick, Wait and
Forget](#how-the-schedulers-pick-wait-and-forget), "State watches").

**State tree paths:**

| Setting | Per-scheduler path | Global path | Default |
|---------|-------------------|-------------|---------|
| `max_pending_messages` | `state_exec.schedulers.<id>.max_pending_messages` | `state_exec.defaults.max_pending_messages` | `1024` |
| `limits.max_alloc_bytes` | `state_exec.schedulers.<id>.limits.max_alloc_bytes` | `state_exec.defaults.limits.max_alloc_bytes` | `16777216` ([§11](#allocation-limit)) |
| `limits.heap_check_steps` | `state_exec.schedulers.<id>.limits.heap_check_steps` | `state_exec.defaults.limits.heap_check_steps` | `4096` ([heap](#memory-state-tree-writes-and-the-measured-heap)) |

```cpp
// Set a global default for all schedulers
root("state_exec.defaults.max_pending_messages").value("512");
sched.load_settings();
// sched.max_pending_messages == 512

// Override for a specific scheduler
root("state_exec.schedulers.worker-1.max_pending_messages").value("2048");
sched.load_settings();
// sched.max_pending_messages == 2048

// "0" means unlimited; invalid values fall back to 1024
```

After `load_settings()`, the scheduler publishes its effective
configuration back to the state tree:

- `state_exec.schedulers.<id>.max_pending_messages` — the resolved cap
- `state_exec.schedulers.<id>.limits.max_alloc_bytes` — the resolved per-call allocation limit
- `state_exec.schedulers.<id>.limits.heap_check_steps` — the resolved heap re-measure interval
- `state_exec.schedulers.<id>.policy` — `"round_robin"`, `"priority"`, or `"priority_rr"`

The published `policy` is a report: a scheduler's policy is fixed when it is built, and
`load_settings()` does not change it. `state_exec.policy`, which chooses the policy of
`app::exec_scheduler()` when it is first built, is described in [Priorities](#priorities).

**App-level settings.** These configure the app's own objects, not a scheduler `load_settings()`
reads. Each is read once, when that object is built, and a later change does nothing
([Which Scheduler Runs a Program](#which-scheduler-runs-a-program)):

| Setting | Read when | Values | Default |
|---------|-----------|--------|---------|
| `state_exec.policy` | `app::exec_scheduler()` is first built; each pycvc `Exec(app)` given no policy | `round_robin`, `priority`, `priority_rr` (anything else is logged) | `round_robin` |
| `state_exec.locks.threading` | the app's lock manager is made ([Locks](#locks-with-lock)) | `auto`, `single`, `shared` (anything else is logged and `auto` used) | `auto` |
| `state_exec.threads` | with `state_exec.locks.threading`, by `auto`; and when the app's pool is built (`app::exec_pool()`), for its worker count, unless the host gives `pool_options` ([Execution Groups and the Pool](#execution-groups-and-the-pool)). The `CVC_EXEC_THREADS` environment variable overrides it for both | a whole number, or `auto` (anything else is logged and 0 used) | unset (0: every pump on the calling thread) |
| `state_exec.cpu_set` | the app's pool is built, unless the host gives `pool_options` | `performance` (workers on the highest efficiency class only), `all` (anything else is logged and `performance` used) | `performance` |
| `state_exec.deterministic` | the app's pool is built, unless the host gives `pool_options`; by `exec_pump_frame()` for group 0 when no pool exists | `true`, `1`, `on`, `yes`; `false`, `0`, `off`, `no` (anything else is logged and `false` used) | `false` |
| `state_exec.process_class` | `app::exec_scheduler()` is first built ([THREAD_POOL.md](THREAD_POOL.md)) | `background`, `utility`, `normal` (anything else is logged and ignored) | unset (the OS's) |
| `state_exec.groups.priority_weights` | the app's pool is built, unless the host gives `pool_options` (threaded execution's S2c): under a priority policy, each group's share of the workers weighted by its best runnable priority (APP_API.md, `exec_pool()`) | `true`, `1`, `on`, `yes`; `false`, `0`, `off`, `no` (anything else is logged and `false` used) | `false` |
| `state_exec.worker_class` | the app's pool is built, unless the host gives `pool_options` (S2c): the thread class each worker applies as it starts; the calling thread keeps its own ([THREAD_POOL.md](THREAD_POOL.md)) | `background`, `utility`, `normal` (anything else is logged and `normal` used) | `normal` |

`state_exec.slice_steps`, `state_exec.slice_seconds`, `state_exec.long_step_ms` and
`state_exec.groups.ingress_cap` are not read once: each async scheduler reads them under its watch
root when a run loop starts after a change under `state_exec`
([Runs](#runs-several-steps-a-pick-slice_steps), [The long-step monitor](#the-long-step-monitor)).
`state_exec.groups.ingress_cap` (a whole number, 0 for none; missing or empty, 65536) is how many
host posts and sends from other groups an ingress holds undrained before it refuses more (S2b;
[Messages and control across groups](#messages-and-control-across-groups));
`async_scheduler::set_ingress_cap` wins over it.

---

## 8. Distributed Execution

### The exec_coordinator

The `exec_coordinator` manages distributed process execution across
a cluster of nodes.  It handles leader election, process submission
routing, migration, cross-cluster observation, and admin controls.

```cpp
#include <cvc/state/state_exec/exec_coordinator.h>
#include <cvc/state/state_message_bus.h>

using namespace cvc::state_exec;

// Each node creates its own coordinator
scheduler sched;
state_message_bus bus;
exec_coordinator coord;

coord.set_node_id("node-A");
coord.set_cluster_id("cluster-1");
coord.attach_scheduler(&sched);
coord.attach_message_bus(&bus);

// Optional: attach a cluster shard for state tree replication
// coord.attach_shard(&shard);

// Optional: set resource policy
resource_policy policy;
policy.max_processes = 100;
coord.set_resource_policy(policy);

// Start the coordinator (begins leader election)
coord.start();
```

**Threads.** The bus delivers messages on its own threads, so whatever a message does to the
scheduler is posted (`post_control`) and applied between the scheduler's steps, on its thread
(docs/STATE_EXEC_THREADED.md 4.12):

- control messages from other nodes (`pause`, `resume`, `kill`, `send_signal`, `set_priority`),
  fire and forget;
- a submission from another node, which runs in a posted entry and answers the requesting node
  from there. One whose script doesn't parse is answered `accepted: false` with the error, and
  counted in `submissions_received` and `submissions_rejected` (before, the bus swallowed the
  throw: no answer, no count). A local `submit()` of such a script still throws, and counts
  nothing;
- an incoming migration (the ingest);
- `migrate()` and the local `admin_pause`, `admin_resume`, `admin_kill` and
  `admin_set_priority`, so any thread may call them.

Nothing posted happens until the scheduler steps: a host that steps only while a process is
runnable steps for a posted command too (`has_runnable() || has_pending_control()`, as
`cvc serve` does). `submit()` (locally), `ps_all()`, `cluster_stats()`, `emit_heartbeat()` and
`emit_status_broadcast()` read or change the scheduler directly, so they are scheduler-thread
calls. An entry the coordinator posted holds it through a weak token, so an entry applied, or
dropped by the scheduler's destructor, after the coordinator is gone does nothing. The token
doesn't wait for an entry running on another thread: destroy the coordinator on its scheduler's
thread, or while nothing pumps the scheduler.

**On the app's pool** (threaded execution's S2c; STATE_EXEC_THREADED.md 4.12). In place of
`attach_scheduler`, `attach_pool(app, groups)` runs this node's jobs in job groups on the app's
`exec_pool`. It is test-only for now: the CLI keeps `attach_scheduler`.

```cpp
cvc::app app;                    // outlives the coordinator, or detach_pool() first
exec_coordinator coord;
coord.set_node_id("node-A");     // before attach_pool: it names the jobs' owner
coord.attach_pool(app, 4);       // 4 job groups (0: the pool's threads, at least 1)
coord.attach_message_bus(&bus);
coord.start();
auto r = coord.submit("(fib 20)", {}, exec_coordinator::job_group::own); // a group of its own
while (running) coord.service_jobs();   // on the attaching thread: reap, start, re-attach
coord.detach_pool();                    // or the destructor, on the attaching thread
```

- Every job runs under the owner `coordinator:<node_id>`, whatever `execute_options::owner` says.
  A `job_group::shared` job (`submit(script, opts)`'s) goes to the job group with the fewest live
  processes; a `job_group::own` job gets a group made for it, destroyed once the job ended and was
  reaped. An own job submitted off the attaching thread, or from a job's callback, is queued for
  the next `service_jobs()` and answered `{-1, true, "", node}`.
- Any thread may call `submit`, the `admin_*` controls, `ps_all()`, `cluster_stats()` and the
  heartbeats: submissions are placed in the groups, controls are routed to the job's group, and
  the reads use the groups' published rows (as of each group's last run loop). A control of a pid
  that is not one of this node's jobs gives false.
- `max_processes` counts the jobs live in the groups and the own jobs queued or starting; a job
  that ended and is not reaped yet no longer counts, and one moving between job groups can be
  counted 0 or 2 times for that moment.
- An expression (`submit(value_t)`) is refused ("expression submission is not supported on a
  pool-attached coordinator"), and so are `migrate()` and an incoming migration ("migrate is not
  supported on a pool-attached coordinator", counted in `stats().migrations_failed`), until the
  move between hosts reaches the pool.
- `service_jobs()` and `detach_pool()` run on the attaching thread only: from another thread both
  throw `std::logic_error`, and destroying the coordinator there aborts. Inside pool work (a job's
  callback, `service_jobs()` itself, a pump of the coordinator's groups) `service_jobs()` does
  nothing and returns false, and `detach_pool()` throws `std::logic_error`. `detach_pool()`
  waits for the calls in progress on other threads, kills the jobs and tears the groups down;
  later calls get "no scheduler attached", false, or nothing listed. A job group whose pump failed
  is attached again, counted in `stats().job_groups_failed`.

### Multi-Node Setup

In a multi-node cluster, each node has its own `exec_coordinator`,
`scheduler`, and they share messages through the `state_message_bus`:

```cpp
// Node A
scheduler sched_a;
state_message_bus shared_bus;  // in production, transport layer bridges these
exec_coordinator coord_a;
coord_a.set_node_id("node-A");
coord_a.set_cluster_id("cluster-1");
coord_a.attach_scheduler(&sched_a);
coord_a.attach_message_bus(&shared_bus);
coord_a.start();

// Node B
scheduler sched_b;
exec_coordinator coord_b;
coord_b.set_node_id("node-B");
coord_b.set_cluster_id("cluster-1");
coord_b.attach_scheduler(&sched_b);
coord_b.attach_message_bus(&shared_bus);
coord_b.start();
```

### Submitting to a Cluster

```cpp
// submit() routes through the leader
auto result = coord.submit("(+ 1 2)");
if (result.accepted) {
    std::cout << "PID: " << result.pid
              << " on node: " << result.node_id << "\n";
}

// With options
execute_options opts;
opts.name = "cluster-job";
opts.uid  = "alice";
auto result = coord.submit("(fib 20)", opts);
```

### Cross-Cluster Observation

```cpp
// List all processes across all nodes
auto all_procs = coord.ps_all();
for (auto& cp : all_procs) {
    std::cout << cp.node_id << ": pid=" << cp.info.pid
              << " name=" << cp.info.name << "\n";
}

// Cluster-wide statistics
auto cstats = coord.cluster_stats();
std::cout << "Total processes: " << cstats.total_processes
          << " running: " << cstats.total_running << "\n";
```

### Admin Controls

```cpp
// Control processes on specific nodes (leader only): true once the control message is sent
coord.admin_pause(pid, "node-B");
coord.admin_resume(pid, "node-B");
coord.admin_kill(pid, "node-B");

// On this node (no node, or its own): posted to the scheduler and applied at its next step.
// True once posted, an unknown pid included; false with no scheduler attached. With a pool
// attached: routed to the job's group, and false for a pid that is not one of this node's jobs.
coord.admin_kill(pid);

// Push a resource policy to the entire cluster
coord.admin_set_policy(policy);

// Hand off leadership to another node
coord.admin_handoff("node-B");
```

### Leader Election

The coordinator uses a **Bully Algorithm** for leader election.  Exactly one
node per cluster is elected *leader* (the scheduling node).  All `submit()`
calls are routed through the leader, which decides where processes run.

#### What triggers an election

| Trigger | Description |
|---------|-------------|
| Startup (no leader known) | `start()` sees `leader_node_id_` is empty |
| Leader death/eviction | Membership event with `kind >= 2` for the current leader |
| Explicit request | Calling `request_election()` programmatically |
| Receiving `election-start` from a lower-priority node | Responds with `election-alive` and starts own election |

#### Election message format

All messages are JSON, sent to path `__state_exec.<cluster_id>.election`
with MIME type `application/x-state-exec-election`.

**`election-start`** — candidacy announcement:
```json
{
  "type": "election-start",
  "node_id": "node-A",
  "priority": 10,
  "timestamp": 1716588123456789
}
```

**`election-alive`** — bully response ("I outrank you, stand down"):
```json
{
  "type": "election-alive",
  "node_id": "node-B",
  "priority": 20
}
```

**`election-victory`** — leader declaration:
```json
{
  "type": "election-victory",
  "node_id": "node-B"
}
```

#### Winner determination

The bully comparison is:
1. **Higher `election_priority`** wins outright.
2. **Equal priority** → lexicographically greater `node_id` wins.

```cpp
bool we_win = (our_priority > sender_priority) ||
              (our_priority == sender_priority && our_node_id > sender_node_id);
```

#### Protocol flow

```
Node A starts → no leader known → broadcast "election-start"
  │
  ├─ Nodes with HIGHER priority (or same + higher node_id):
  │    → Reply with "election-alive"
  │    → Start their own election
  │    → Node A sees "election-alive" from superior → stands down
  │
  └─ If no "election-alive" arrives within election_timeout:
       → Node A calls declare_victory()
       → Broadcasts "election-victory"
       → All other nodes accept Node A as leader
```

The timeout is checked opportunistically on heartbeat reception.  If no
superior node responds within `election_timeout` milliseconds, the
candidate self-declares.

#### State transitions

| State | `is_leader` | `election_in_progress` | `leader_node_id` |
|-------|:-----------:|:----------------------:|-------------------|
| Startup | false | false | `""` |
| Candidate | false | true | `""` (or stale) |
| Follower | false | false | `"<other_node>"` |
| Leader | true | false | `"<self>"` |

- `start()` → **Candidate** (starts election if no leader known)
- Election timeout expires → **Leader** (via `declare_victory()`)
- Receive `election-alive` from superior → stand down (stay Follower)
- Receive `election-victory` → **Follower** (accept new leader)
- Leader dies → **Candidate** (re-election triggered)

#### Heartbeats

The leader periodically broadcasts heartbeat messages to
`__state_exec.<cluster_id>.heartbeat`:

```json
{
  "node_id": "node-B",
  "is_leader": true,
  "stats": "<serialized scheduler_stats>"
}
```

Heartbeats serve three purposes:
1. Prove liveness of the leader to followers.
2. Propagate cluster-wide statistics for observation.
3. Trigger election-timeout convergence (checked on receipt).

#### Configuration

```cpp
exec_coordinator::config cfg;
cfg.heartbeat_interval = std::chrono::milliseconds(2000);  // send heartbeat every 2s
cfg.election_timeout   = std::chrono::milliseconds(3000);  // wait 3s before declaring victory
cfg.election_priority  = 10;  // higher = more likely to win
coord.set_config(cfg);
```

#### Voluntary leadership transfer

A leader can hand off leadership without a full re-election:

```cpp
// Current leader voluntarily transfers to node-B
coord.admin_handoff("node-B");
// Broadcasts election-victory with node-B's ID
// All nodes (including self) accept node-B as new leader
```

#### Single-node clusters

When only one node exists in the cluster, the election completes
immediately: no `election-alive` arrives within the timeout, so the
node declares itself leader.  In tests, the `make_leader()` helper
short-circuits this by directly injecting an `election-victory` message.

---

## 9. Process Migration

A program moves a process itself, within its app, with `snapshot` and `restore` (below): the
process goes on from where it was, and ends as it would have.

A host can migrate a process from one node to another: pause → serialize → send → start on the
target → kill on the source. Today only the process's metadata travels. The target starts a new
process that runs `nil` under that metadata, so the program does not go on there from where it
was (see "What Migrates" below). Carrying the program itself is Stage M of
[`docs/STATE_EXEC_THREADED.md`](STATE_EXEC_THREADED.md) 4.20. No verb asks for such a
migration: a program moves processes only within its app.

### Initiating Migration (C++)

```cpp
// Migrate process with given PID to node-B. Any thread may call it: the work runs on the
// scheduler's thread at its next step, so success means "requested" ({true, -1, "node-B", ""}).
auto result = coord.migrate(pid, "node-B");
if (!result.success)
    std::cerr << "Migration refused: " << result.error << "\n";  // no scheduler, or this node

// After the scheduler's next step, in coord.stats(): migrations_failed counts a pid that was
// gone, or neither ready nor running, and a serialize or send that failed; migrations_initiated
// counts a migration sent; migrations_kill_failed counts a sent one whose source survived its
// kill.
auto stats = coord.stats();
```

`migrate()` posts one entry that pauses the process, serializes it, sends it and kills it, all
on the scheduler's thread. The target ingests it in a posted entry of its own.

- A serialize or send that fails resumes the process, which runs on here, and counts the
  migration once, as failed.
- A kill of the source that throws after the send is tried once more. If the process is still
  alive then, it is left paused, never resumed, rather than run on both nodes, and counted in
  `migrations_kill_failed`: the host decides what becomes of it, with `admin_kill`, or a resume
  to keep it here.

### A program moves a process: snapshot and restore

`(snapshot pid [end])` gives process `pid`'s snapshot as bytes. With a true `end`, the process is
killed in the same between-steps action, once the snapshot is taken, so nothing it does after the
snapshot is lost. Its exit error is `"moved"` (`kMovedExitError`, `process_snapshot.h`), and
Ariadne, which warns of a document's child that ended killed, leaves such a one out. `(restore snap [name])` starts a new process from the bytes, as the caller's
child, and gives its pid. Together they move a process: it goes on from where it was, and it ends
as it would have, with the same result after the same number of steps.

```lisp
;; A child that sums 1..300, then sends the sum and the steps it took.
(set busy "(begin (set n 0) (set i 0)
             (while (< i 300) (begin (set i (+ i 1)) (set n (+ n i))))
             (msg-send \"sums\" (str n))
             (msg-send \"steps\" (str (get-attr (inspect (self-pid)) \"steps\"))))")
(spawn busy)                          ; left alone
(set alone (list (get-attr (msg-recv "sums") "payload") (get-attr (msg-recv "steps") "payload")))
(set c (spawn busy))
(sleep 0)                             ; c runs a few steps
(set moved (restore (snapshot c #t))) ; c ends there; a new child goes on from where it was
(set after (list (get-attr (msg-recv "sums") "payload") (get-attr (msg-recv "steps") "payload")))
(list alone after (get-attr (inspect c) "exit_error"))
;; → (("45150" "8138") ("45150" "8138") "moved") under cvc exec
```

The caller waits at `snapshot` for the scheduler to take it between steps: a process is never
taken mid-step, and a process can't snapshot itself (`RuntimeError`, `reason` `"current"`). A
host's call, made between steps, takes it at once. A snapshot keeps what
`state_value_codec.h` says (below): the stack, the variables, user classes, range loops, the
park (a restored receiver waits on its channel again and gets the next message sent there),
watches, signal handlers, pending signals and what the process has used.

**Refusals.** A process that can't be taken now is a `RuntimeError` whose `reason` names why and
whose `pid` names the process, and the process goes on, `end` or not. The reasons are those of
`async_scheduler::can_snapshot` (on the sync scheduler, `scheduler::snapshot_refusal`):
`"async call"` (one in flight, which can't resume after a restore), `"holder"` and
`"lock wait"`, `"data work"`, `"shared"` (the isolation walk found a value it holds that another
process reaches, as a fork's child shares its parent's frames), `"channel flow"` (a channel with
IO-1 state, a `tee:`'s target included, or a bound stdin, stdout or stderr); then `"unwritable"` (the codec refused a value: a generator other than a range, a
host object), and `"too big"` (more bytes than the caller may allocate at once,
`limits.max_alloc_bytes`).

**Whose processes.** A pid of another owner, or not in the caller's execution group, is nil, as
`kill` finds it. A process of another user, or one outside the caller's chroot, is a
`PermissionError` (`reason` `"uid"` or `"scope"`): its snapshot holds its values, and the bytes
are readable.

**The checksum and the seal.** A snapshot's bytes are `cvcsnap1`, its checksum, its seal, then
its state (`encode_state_entries`, `process_snapshot.h`). `restore` checks the checksum, then the
seal, before it decodes anything, and either refusal restores nothing:

- The checksum is `snapshot_digest` (`snapshot_digest.h`) over the state, made on the source when
  the snapshot is taken: `sha256:` and 64 hex digits, the digest the shell's moves check. A
  restore makes it again over the state it got; bytes that changed after the snapshot was taken
  (in a store, on a wire) are a `ValueError` with `reason` `"checksum"`, whose message is
  `check_snapshot_digest`'s `checksum mismatch: sent sha256:..., got sha256:...`.
- The seal is an HMAC-SHA256 over the prefix, the checksum and the state, under a key of the app's
  own (`cvc::app`, made at its first seal). A checksum shows the bytes are the ones taken, not
  that this app took them: a program holds the bytes and can make a checksum for any it writes,
  and the evaluator trusts a decoded frame (its indexes and slots), so a forged frame could read
  out of bounds. Bytes the app did not seal, bytes edited with their checksum made again, and
  another app's are a `ValueError` with `reason` `"seal"`. A host whose snapshots must restore in
  another app (another run, another process) gives both the same key, with `set_snapshot_key`.

**A move that survives a refused restore.** `(snapshot pid #t)` ends the process when the
snapshot is taken, so a refused restore leaves nothing running. A move whose bytes travel (a
store, a wire) keeps the source until the restore took:

```lisp
(pause c)                                       ; c holds still
(set m (try (restore (snapshot c)) (catch (ValueError e) nil)))
(if m (kill c) (resume c))                      ; refused: c goes on where it was
```

**What a restore gives.** A restored process takes nothing from its snapshot that its restorer
lacks. A sealed snapshot may have been taken from a more privileged process, so the restore
gives it the restorer's identity, `restore_env::admit` in `state_value_codec.h`:

- the restorer's uid, owner and owner root, with the restorer as its parent, and a priority and
  floor clamped as a spawned child's are;
- the restorer's natives, from its spawn context as a spawned child's (without one the bare
  builtins, or `make_spawn_context()`'s when the restorer's stdio is bound, as `spawn` gives): a
  native the snapshot's process had that the restorer's children lack is unbound;
- the restorer's stdio binding, as `spawn` copies it (a bound process can't be snapshotted, so a
  snapshot has none);
- each limit the lower of the snapshot's and the restorer's (`max_steps`, `max_time`,
  `max_step_time`, `max_memory`, `max_messages`, `max_message_bytes`, `max_alloc_bytes`,
  `heap_check_steps`), and an async rate no lower than the restorer's;
- the restorer's chroot, which must be the one the snapshot's process ran at, and a channel wait
  only on a key the restorer could wait on (its own, a grant's, a declared global, a '#' key a
  sandbox owns): otherwise a `PermissionError` (`reason` `"scope"` or `"channel"`), and nothing
  starts.

Its pid is new, and pids inside its values are not rewritten.

**In Ariadne.** Both verbs are sandbox-safe. A sandboxed program's `snapshot` reaches only its
own scope's processes in its own group (another's pid is a `PermissionError`), and its `restore`
counts against its 64 live processes, as `spawn` and `fork` do. `has?` answers true for both.

A process moves within its app. Moving it to another execution group of its spawn set stays the
host's (`cvc::exec_pool::move`, [Moving a process between groups](#moving-a-process-between-groups)),
and to another node, the coordinator's metadata-only `migrate` above: no verb asks for either.

### What Migrates

Metadata only. `serialize_process_for_migration` (`exec_coordinator.cpp`) writes a small JSON
record, and `ingest_migrated_process` on the target submits `nil` with what the record gives:

- the name (`"migrated"` if it has none);
- the base priority and its floor, with whether a host gave the floor; the target then applies
  its own policy's floor over them;
- the UID and GID;
- `max_memory`, `max_time` and `max_messages`.

The record also carries `parent_pid`, `step_count` and `elapsed_time`, which the target does not
apply.

### What Does Not Migrate

- The evaluator state: the stack, the variables and where the program was. The new process on the
  target runs `nil` and finishes. The source writes no snapshot: `encode_process`, which a
  scheduler's `snapshot()` uses, is not called.
- `max_steps`, `max_step_time`, `max_message_bytes` and the other limits not listed above.
- The owner, the owner root, the chroot and the account.
- What the process has used (steps, time, messages, async charges).
- Signal handlers, pending signals, watches and messages waiting on its channels.
- Open file handles or OS resources
- The `on_complete` callback
- Memory tracker ownership (re-registered on target)

A scheduler's own `snapshot()` and `restore()` carry far more: the evaluator state, the limits,
what the process has used and its signal handlers. The header comment of `state_value_codec.h`
says what a snapshot keeps and what it leaves out.

### Snapshots, restores and freezing (Stage M's codec part)

Since MC.3-MC.5 (`docs/roadmap/ARIADNE_SHELL_SH17.md` section 6), a snapshot also keeps:

- **The park.** A process parked in `msg-recv`, a channel `(await f [seconds])`, a `sleep` or an
  `(await v)` is restored parked, on both schedulers, with what was left of its time. A restored
  receiver takes a message already waiting on its key, or subscribes at the key's home in another
  group. The async scheduler's frame waits wait for its next `wake_awaiting()`; the sync scheduler
  has no frames, so there the wait is over at once. An await on an async call is not parked again:
  the call can't resume after a restore, and the await raises `RuntimeError` when the process
  runs. A process parked inside a call that runs as deep-data work (a method `send` calls,
  `apply`, `map`) is not parked again either: its stack is cut back to that call, which runs
  again and parks again. Like any deep-data work in flight, what the call took (a message it had
  received included) and did before the snapshot is lost or done again. The channel is the key the process's own context resolved (its chroot's),
  whichever context restores it.
- **A running handler.** A snapshot taken inside a signal or watch handler keeps the program it
  interrupted, so the restored process finishes the handler and goes on with that program.
- **Watches and pending signals.** Each watch's handler, path and last value seen, the next watch
  id, the watch events and the signals waiting. The restoring scheduler pins each watch at the
  process's root (a chrooted process's node at its `root_path`, under the restore context's root
  or else the watch root the host sets before it restores: with neither, the restore is refused,
  `std::invalid_argument`; else the context's root or the watch root), and a change made since the
  snapshot is delivered after the restore. Restored with a context (`restore_with`,
  `restore_family`), the context's `state-unwatch` knows a restored watch.
- **User classes.** A class's methods are closures in its dict. Its constructor and an `init` or
  `finalize` it inherits hold only class dicts, and are written as those dicts and made again, so
  `(Name ...)` constructs and an instance's methods work after a restore.
- **Ranges.** A `range` generator is written as where it is and where it ends, so a
  `(for x (range n) ...)` goes on from where it was; one held twice (the loop's and a binding's)
  is still one. Any other generator refuses the snapshot,
  with a `runtime_error` naming where it is ("bound to 'g'").

An older snapshot still decodes: one written before MC.3 restores ready and without watches.

`async_scheduler::freeze(pid)` and `thaw(pid)` hold a process out of the run queue:

```cpp
sched.freeze(pid);   // ready, paused or parked; not running, not ended
// ... a message to its key, its timer, a frame boundary: applied as they come ...
sched.thaw(pid);     // it runs from its next pick, with what came while it was frozen
```

- A parked process stays parked, and a wake that falls due while it is frozen is applied as it
  comes (its frame takes the message, its status is ready), so the first one wins, in order. It
  runs only once thawed. A frozen lock waiter may be granted its lock meanwhile, and holds it until
  it runs.
- `pause` and `resume` keep their meaning: a frozen paused process is still paused once thawed.
- A move refuses a frozen process (not ready), and the codec writes it as its status says (ready,
  paused or parked), not as frozen.

### Families: snapshot, restore and moved-away pids (MC.6-MC.8)

A running application's processes (SH17f) move together, so what they share stays shared:

```cpp
family_options opts;
opts.key_roots = {mount_root + ".channels"}; // the messages waiting there travel with the family
for (int pid : pids)
  sched.freeze(pid);
family_check check = sched.snapshot_family(pids, node, opts); // node: empty
if (!check.ok())
  log(check.message); // "snapshot: pid 12 shares a list with pid 7 (global_env.acc[3])"

// In the process it moves to: one environment per context group, built by the host, pids kept.
family_restored back = target.restore_family(
    node, [&](const process &p) { return restore_env{env_for(p), keep_for(p), context_for(p)}; },
    family_pids::keep);
for (int pid : back.pids)
  target.thaw(pid); // restored frozen

// Back in the source: the forwarder first, then the entries marked, then the copies killed.
app.exec_router().set_moved_away_forwarder([&](const directory_entry &e, const control_cmd &c) {
  return pipe.try_post(e.moved->place, e.moved->pid, c); // any thread, quick, never c.done
});
sched.moved_away(pids, "sandbox:3", back.pid_map); // before the copies' reap
for (int pid : pids)
  sched.kill(pid);
// What was sent on the family's keys since the snapshot goes on after it.
for (family_messages &m : sched.take_pending_messages(opts.key_roots, check.carried))
  pipe.forward(m);
```

The host holds or forwards sends under the family's keys from the snapshot until it switches their
route: a frozen copy here still takes a delivery, which `take_pending_messages` can't return. Nothing
else may take from those keys meanwhile, since the take counts the carried messages from the front.
A snapshot taken mid-step is refused (`current`), and a value the codec can't write (a closure
generator) is refused as `unwritable`.

**`can_snapshot`**
- It refuses an unknown member, one being stepped, deep-data work, an async call in flight, and a
  lock wait or hold.
- It also refuses anything the isolation walk finds reached by a process outside the family, or by
  a message waiting on another key.
- A refusal names the member, the object's path and the outsider. Nothing is written.

**`restore_family`**
- `family_pids::keep` is refused, with nothing restored, if a pid is taken; otherwise the pid
  source draws past the kept pids. `remap` returns the map; parent links inside the family follow,
  and one outside it becomes -1.
- The family's messages wait on their keys again before the members come back.
- `env_for` is called once per context group: members that shared a keep_alive, a fork family, or
  a global scope. The group's members share what it returns. A spawned child is not its parent's
  fork family: it gets its own environment.
- Each member's natives are bound in its own global scope. Every scope the walk made is
  reconnected to its first member's natives; a scope several members' natives reach gets only the
  names all of them bind.
- With a context, watches pin at its root and are recorded in its registry.

**Moved-away entries**
- `moved_away` writes only entries of the scheduler's own group, before the copies' reap (a live
  copy still takes its own controls, so it can come before the kills).
- A moved-away directory entry stays until `exec_directory::forget_moved_away` (one pid) or
  `forget_moved_away_to(place)`, the copy's reap included.
- A program's `(kill pid)`, `(pause pid)` or `(resume pid)` for that pid from the same owner, and a
  posted kill, pause, resume, signal or set_priority, go to the forwarder: `#t` if it took the
  control, `#f` with none set. A posted control's `done` hears `true` only when it was taken.

---

## 10. Access Control Model

### UID/GID Inheritance

Every process has a `uid` and `gid` set at creation time.  When a
process spawns a child via the `spawn` intrinsic, the child inherits
the parent's UID:

```cpp
execute_options opts;
opts.uid = "alice";
opts.gid = "engineers";
int pid = sched.execute(std::string(R"(
    (begin
      ;; self-uid returns "alice"
      (set parent-uid (self-uid))
      ;; Spawn a child — it inherits our UID
      (set child (spawn "(self-uid)" "child-proc"))
      parent-uid)
)"), opts);
```

### Fork Inherits ACL

When a process forks, the child inherits all parent properties
including UID, GID, priority, and resource limits:

```cpp
execute_options opts;
opts.uid = "alice";
opts.gid = "engineers";
int parent = sched.execute(std::string("(begin 1 2 3)"), opts);
sched.step();
int child = sched.fork(parent);

auto child_info = sched.get_process_info(child);
assert(child_info->uid == "alice");
assert(child_info->gid == "engineers");
```

### Local Sovereignty Model

`state_exec` uses a **local sovereignty** model: the local scheduler
does not enforce access control on state tree operations.  Any process
on a node can read/write any state path on that node.

Access control is enforced at the **cluster consensus boundary** — when
a state mutation propagates through `state_cluster_shard`, the shard's
write policy, authority map, and delegation system decide whether the
write is accepted or rejected by other nodes.

This means:
- Processes are trusted within their local node
- The UID/GID on a process primarily serves as *identity* for auditing,
  cross-node permission checks, and cluster-level policy enforcement
- Cross-node admin commands (kill, pause, resume) go through the
  `exec_coordinator` which is leader-gated

### Resource Policy as ACL

The `resource_policy` acts as a form of access control by limiting
what processes can do:

```cpp
resource_policy policy;
policy.max_processes     = 10;    // cap concurrency
policy.max_memory_max    = 1024 * 1024;  // 1 MB per process
policy.max_steps_max     = 50000; // prevent runaway computation
policy.enforce = resource_policy::mode::strict;  // reject violations

coord.set_resource_policy(policy);
// Now any submit() that requests more than these limits is rejected
```

---

## 11. Standard Library

Six modules of native functions sit beside the builtins: `string`, `bytes`, `math`,
`collections`, `volume` and `mesh`. Every environment made by
`builtins::make_default_environment()` reaches them,
so every host does without an import step:

- the sync and async schedulers' default environment (`cvc exec`, `app::exec_scheduler()`);
- Ariadne's `init:`, action (`on:`) and resident lanes;
- pycvc's `Exec`.

```lisp
(string.length "café")        ;; => 4
(math.sqrt 16)                ;; => 4
(collections.reverse (list 1 2 3)) ;; => (3 2 1)
```

Every name carries its module prefix, so none clashes with a builtin: `length`, `range` and
`slice` are still the builtins, and `string.length` or `collections.range` are the stdlib.

### How the modules are loaded

`stdlib_registry::make_scope()` builds a scope holding every function of a new
`stdlib_registry`'s built-in modules. `make_default_environment()` links one of its own as its
outer scope (an app's `frozen_builtins(app)` shares its one among the app's groups), so a lookup
that misses the builtins falls through to it. Nothing is copied into the environment itself, and
nothing is shared between apps.

The shared scope is frozen. `set`, `defun` and `environment::set_existing()` never write into
it: a program that rebinds a stdlib name shadows it in its own scope, and other programs keep
the real function. To share DSL functions between programs, an Ariadne document declares them in a
`functions:` block, which its runtime runs ahead of each of its programs and can grant to the
modules it loads (docs/ARIADNE.md §6.6).

```lisp
(set string.length 42)
string.length                 ;; => 42 in this program only
```

Downstream C++ code can build its own `stdlib_registry`, add modules with
`register_function()`, and import them into an environment it owns:

```cpp
#include <cvc/state/state_exec/stdlib.h>

stdlib_registry mine;
mine.register_function("geo", "geo.area", area_fn);
mine.import_module("geo", env);                       // every function of the module
mine.import_module("geo", env, {"geo.area"});         // or a subset
```

### Allocation limit

The per-process `max_memory` check runs between steps, and the heap it counts is measured after
the fact (§7), so neither can stop `(collections.range 1000000000)` from allocating. Each
function whose result can be larger than all of its arguments therefore works out the result's
size and fails before building it when it is over the limit. A sliced function (next section)
checks as soon as it has counted, before it builds anything. The checked functions are:

- `string.split`, `string.join`, `string.replace`, `bytes.concat`;
- `collections.range`, `collections.zip`, `collections.flatten`, `collections.dict-merge`;
- `volume.new`, `volume.from-list`, `volume.fill`, `volume.sub`, `volume.to-list`, and the first
  write to a volume the program shares, which copies it;
- `mesh.add`, `mesh.fill`, `mesh.compute-normals`, `mesh.merge`, `m["colors"] <- xs`, and the first
  write to an array of a mesh the program shares, which copies that array;
- the builtins `str-concat` and `collect`.

The limit for a step is the tighter of two values:

1. the tree setting `limits.max_alloc_bytes` (table below; `0` means no limit of its own);
2. what is left of the process's `max_memory`, when it has one: after its state-tree writes and
   its last measured heap share (§7).

| Setting | Per-scheduler path | Global path | Default |
|---------|-------------------|-------------|---------|
| `limits.max_alloc_bytes` | `state_exec.schedulers.<id>.limits.max_alloc_bytes` | `state_exec.defaults.limits.max_alloc_bytes` | `16777216` (16 MiB) |

The sync scheduler resolves it in `load_settings()` and publishes the effective value under
`state_exec.schedulers.<id>.limits.max_alloc_bytes`. The async scheduler (the app's exec
scheduler, and the one inside pycvc's `Exec`) reads the global path on every submission. A
bare evaluator, or a native called directly from C++, gets the 16 MiB default.

A call over the limit is a runtime error naming the function. The async scheduler kills the
process with it as the exit error; the sync scheduler's `run()` throws it:

```lisp
(collections.range 1000000000)
;; error: collections.range: the result needs <n> bytes, over the allocation limit of
;;        16777216 bytes (limits.max_alloc_bytes, or what is left of max_memory)
```

### Sliced work

These functions do their work as a data job (`data_job.h`; "Deep data on the executor" in
`docs/STATE_EXEC_GRAMMAR.md`): `string.split`, `string.join`, `string.replace`,
`string.encode`, `bytes.slice`, `bytes.concat`, `bytes.decode`, `bytes.from-list`,
`bytes.to-list`, every `collections.*`
function, what walks a volume's voxels (`volume.new`, `from-list`, `fill`, `min`, `max`, `sub`,
`to-list`, and the copy a first write makes), what walks a mesh's arrays (`mesh.fill`,
`compute-normals`, `extents`, `merge`, `m["colors"] <- xs`, and the copy a first write makes), and
the intrinsics `state-json` and `state-from-json`.

`state-json` and `state-from-json` run `cvc::state`'s own writer and reader
(`cvc/state/state_json.h`), the code behind `json()`, `json(j)`, `save()` and `restore()`, so
they produce and accept the same documents. The writer's unit is a node visited. The reader's
is a value scanned, and it scans each value twice: once to check the document, once to set it.
Both also count one unit per 256 bytes. The writer holds the nodes it has yet to visit, so a
node another process removes between slices is still written, as it was when its parent was
read. The document is held to the allocation limit as it grows.

- **Slices.** A slice is `data.step_nodes` nodes: one per element visited, and one per 256
  bytes (`kDataNodeBytes`) scanned or copied. With `data.step_nodes` = N the call does one
  slice in its own step. The rest runs N nodes per **data step** while the call waits. Data
  steps count against `max_steps` and `max_time`, and other processes run between them. A call
  that fits in one slice takes no extra step.
- **Defaults.** The app's exec scheduler, pycvc's `Exec` and Ariadne predicates slice 1024
  nodes a step (`async_scheduler::host_data_defaults()`). With 0, the sync scheduler's default,
  the work runs whole in the call's step.
- **Calls.** `collections.map`, `filter` and `reduce` hand each call of their function to the
  evaluator running the program, and so do the builtins `apply` and `send`. A native function
  is called right away when the native function the step applies asks for it, and by the
  evaluator, in a data step, when a native function deeper than that asks (so native calls nest
  at most one level; `docs/STATE_EXEC_GRAMMAR.md`, "Native call nesting"). A DSL function runs
  as the process's own frames, so its body's steps are eval steps. The job goes on in the data
  step after it returns, even with `data.step_nodes` = 0. Another native function can do the
  same with `call_function(args.context(), fn, args, who)`.
- **Cost.** `collections.sort` is a stable merge sort, n log n nodes, and `collections.sort-by`
  the same after a node per element to take its key, and one per element to copy it out.
  `collections.unique` costs a node per comparison, and compares lists and dicts with a sliced
  equality walk. `collections.dict-merge` keeps a key index, so it is linear. Every job polls the
  evaluation deadline (`max_time`) about every 64 nodes, and throws `evaluation_timeout` once it
  has passed.
- **While a call runs.** Signals and watch events wait until the call is done. `fork` returns -1
  in a DSL function the job called, and raises `RuntimeError` (`reason` `"data-job"`) from the
  job's own step or a native function it called. A snapshot taken during it restores to the
  call's start: the call runs again, and calls its function again from the first element.
- **Measured** (`state_exec_bench_test` `StdlibJobThroughput`, 1024-node steps, MSVC Release):
  - about 5-20 ns a node for split, join, replace and sort;
  - about 200-370 ns a node for a 256-byte copy such as `string.encode`, including first-touch
    page faults;
  - about 60 ns an element for `collections.map` with a native function, and about 400 ns with
    `(lambda (x) x)`, whose body's eval steps are included.

### In Ariadne predicates

A per-frame predicate (`visible_when`, `bind`, `fmt`, …) runs in a reduced environment. It
gets every stdlib function except `math.random`, which would make a predicate
nondeterministic.

The materializers are safe there because their work is sliced. The step and time caps are
checked between steps, and a predicate always slices: it uses the app tree's
`state_exec.defaults.data.step_nodes`, with 1024 for 0 or unset. A huge call is cut by the caps
(fail-safe, with a warning) instead of stalling the frame, and each call stays under the 16 MiB
allocation limit.

A function a predicate passes to `collections.map`, `filter` or `reduce` runs on the
predicate's own evaluator. The special-form gate, the reduced environment and the caps cover
its body too. The `init:` and action lanes get every function.

### Module: `string` (14 functions)

Indices and lengths count code points, not bytes (`UNICODE_SUPPORT_ROADMAP.md` SE-1).

```lisp
(string.split "a,b,c" ",")           ;; => ("a" "b" "c")
(string.split "né" "")               ;; => ("n" "é")   one element per code point
(string.join (list "a" "b" "c") ",") ;; => "a,b,c"
(string.replace "hello" "l" "r")     ;; => "herro"
(string.trim "  hello  ")            ;; => "hello"
(string.upper "hello")               ;; => "HELLO"   ASCII letters only
(string.lower "HELLO")               ;; => "hello"
(string.starts-with "hello" "he")    ;; => #t
(string.ends-with "hello" "lo")      ;; => #t
(string.contains "hello" "ell")      ;; => #t
(string.substring "hello" 1 3)       ;; => "ell"   (start, length)
(string.char-at "café" 3)            ;; => "é"
(string.length "café")               ;; => 4
(string.byte-length "café")          ;; => 5
(string.encode "café")               ;; => b"caf\xc3\xa9"   utf-8 by default
(string.encode "café" "cp1252")      ;; => b"caf\xe9"
(string.encode "€5" "latin-1")       ;; error: U+20AC has no byte in this code page
(string.encode "€5" "latin-1" (dict "errors" "replace"))  ;; => b"?5"
```

**Encodings** for `string.encode` and `bytes.decode`: `utf-8` (`utf8`, the default), and the
single-byte code pages `latin-1` (`latin1`, `iso-8859-1`), `cp1250` (`windows-1250`), `cp1251`
(`windows-1251`) and `cp1252` (`windows-1252`), the case ignored; any other is a `ValueError`. In a
code page each byte is one code point: `bytes.decode` never fails, and a byte the page leaves
undefined (cp1252's 0x81, 0x8D, 0x8F, 0x90 and 0x9D, for one) decodes to the C1 control of the
same value (U+0081 …), as browsers do, so any bytes decode and encode back. `string.encode`
writes a byte a code point; a code point the page has none for is a `ValueError`, or with the
options `{"errors" "replace"}` a `?`. In `latin-1` each byte is the code point of the same value,
so it is also the way between bytes and text that holds any byte.

### Module: `bytes` (7 functions)

Byte semantics throughout; `string.encode` and `bytes.decode` are the only crossings between
text and bytes.

```lisp
(bytes.length b"\x01\x02")           ;; => 2
(bytes.byte-at b"\x01\xff" 1)        ;; => 255
(bytes.slice b"abcd" 1 2)            ;; => b"bc"   (start, length)
(bytes.concat b"ab" b"cd")           ;; => b"abcd"
(bytes.decode b"caf\xc3\xa9")        ;; => "café"  invalid UTF-8 is an error
(bytes.decode b"caf\xe9" "cp1252")   ;; => "café"
(bytes.from-list (list 36 75 101))  ;; => b"$Ke"   ints 0-255; another value is an error
(bytes.to-list b"\x01\xff")          ;; => (1 255)
```

### Module: `math` (16 functions)

```lisp
(math.sqrt 16)       ;; => 4
(math.abs -5)        ;; => 5
(math.floor 3.7)     ;; => 3       an integer
(math.ceil 3.2)      ;; => 4       an integer
(math.round 3.5)     ;; => 4       an integer
(math.pow 2 10)      ;; => 1024
(math.log 1)         ;; => 0
(math.sin 0)         ;; => 0
(math.cos 0)         ;; => 1
(math.tan 0)         ;; => 0
(math.min 3 7 1 5)   ;; => 1       a float
(math.max 3 7 1 5)   ;; => 7       a float
(math.clamp 15 0 10) ;; => 10      a float
(math.pi)            ;; => 3.14159
(math.e)             ;; => 2.71828
(math.random)        ;; => a float in [0, 1)
```

### Module: `collections` (13 functions)

`collections.map`, `filter` and `reduce` take the list first, then a function. It can be a
builtin, a stdlib function, a host function (pycvc's `register_fn`) or a DSL function
(`lambda`, `defun`). A DSL function runs as the program's own steps (see Sliced work), and
`return` in it returns from it. C++ that calls the registry's function directly, with no
running program, can pass only a native function.

`(collections.sort list)` orders any list, whatever it mixes, in one total order with
`collections.sort-by`'s ranks: nil first; then numbers by value, ints and floats together and
exactly (two ints, and an int against a float: 2^53 + 1 comes after 2^53.0, which equals 2^53),
NaN after every other number; then strings by their bytes; then every other value
(a bool, a list, a dict, a function), in the order it came. It is stable: equal elements keep
their order.

`(collections.sort-by list key [desc])` sorts a list of rows by a key: a string key is a dict
element's field, an integer key a list element's index. It is stable both ways: elements with
equal keys keep their order, ascending and, with `desc` truthy, descending. Numbers compare by
value, as `collections.sort` orders them (exactly, NaN after every other number), and
come before strings. Strings compare naturally: a run of digits compares with a run of digits as
the number it is, so `"1.9"` comes before `"1.10"` and `"build2"` before `"build10"`; anything
else compares by bytes (and two strings that differ only in leading zeros, by bytes). A missing
key (a dict without the field, an index past a list's end, a key of the other kind) or a nil one
sorts first ascending and last descending; any other value sorts after the strings. Descending
reverses the whole order, so a NaN key comes first among the numbers, as a nil key comes last. It
is on Ariadne's read lane, as `collections.sort` is, and an Ariadne table's sort (docs/ARIADNE.md,
*Tables* in §5.3) gives the key and `desc` straight from its `"name"` / `"-name"` value.

```lisp
(collections.map (list 1 4 9) math.sqrt)          ;; => (1 2 3)
(collections.map (list 1 2 3) (lambda (x) (* x x))) ;; => (1 4 9)
(collections.filter (list 1 "a" 2) is-int)        ;; => (1 2)
(collections.filter (list 1 2 3 4) (lambda (x) (= (% x 2) 0))) ;; => (2 4)
(collections.reduce (list 1 2 3) + 0)             ;; => 6
(collections.reduce (list 1 2 3) (lambda (acc x) (+ acc (* x x))) 0) ;; => 14
(collections.zip (list 1 2) (list "a" "b"))       ;; => ((1 "a") (2 "b"))
(collections.flatten (list (list 1 2) 3 (list 4))) ;; => (1 2 3 4)   one level
(collections.sort (list 3 1 2))                   ;; => (1 2 3)   stable
(collections.sort (list "b" (list 1) 2.5 nil "a" 1)) ;; => (nil 1 2.5 "a" "b" (1))   nil, numbers, strings, the rest
(collections.sort-by (list (dict "v" "1.10") (dict "v" "1.9")) "v")      ;; => ({"v": "1.9"} {"v": "1.10"})
(collections.sort-by (list (list 1 "a") (list 2 "b")) 0 t)              ;; => ((2 "b") (1 "a"))   descending
(collections.sort-by (list (list nan) (list 2) (list 1.5)) 0)           ;; => ((1.5) (2) (nan))   NaN after the numbers
(collections.reverse (list 1 2 3))                ;; => (3 2 1)
(collections.range 1 5)                           ;; => (1 2 3 4)
(collections.range 5 0 -2)                        ;; => (5 3 1)
(collections.unique (list 1 2 2 3 3))             ;; => (1 2 3)
(collections.dict-keys (dict "a" 1 "b" 2))        ;; => ("a" "b")
(collections.dict-values (dict "a" 1 "b" 2))      ;; => (1 2)
(collections.dict-merge (dict "a" 1) (dict "b" 2)) ;; => {"a": 1, "b": 2}
```

### Module: `volume` (14 functions)

A volume (`(type-of v)` is `"volume"`) is a grid of voxels of one type, in a box in world
coordinates. `v[x, y, z]` reads a voxel and `(<- v[x, y, z] 1.5)` writes one, so a filter can be
written in the language ([CLEW.md](CLEW.md#volumes) has one). `v[x, y, z]++` and the other steps
work too. The indices are three ints, `x` fastest; one outside the volume is an `IndexError`,
anything but three ints a `TypeError`.

**Voxels.** The types are `unsigned char`, `unsigned short`, `unsigned int`, `float`, `double`,
`uint64`, `char` (signed), `int` and `int64`.
- A `float` or `double` volume reads floats and takes an int or a float. A `float` one rounds what it
  is given to the nearest it holds.
- Any other volume reads ints and takes only an int in its type's range. Anything else, 300 or 1.5
  in a volume of `unsigned char`, is a `ValueError`: nothing is clamped, wrapped or converted. So
  convert first: `(<- v[0, 0, 0] (int x))`.
- A `uint64` voxel past the largest int (2^63 - 1) can't be read as an int: a `ValueError`.

**Writes are the program's own.** A write goes in place and shows through every name, list or
argument that holds the same volume, as `set-nth`'s does. A volume the program shares with anything
else (one read from the state tree, passed to a kernel or stored) is copied on the first write
after that, and the write goes to the copy. So the stored volume changes only when the program
stores its own:

```lisp
(set v (state-data-get "ct"))
(<- v[0, 0, 0] 0)          ;; v is a copy now; ct's volume is as it was
(state-data-set "ct" v)    ;; and now it is v's
```

A node under a read-only link is the exception: reads go through the link and writes do not, so the
stored volume stays as it was and nothing is raised. An `.ari` document's `data.<name>` is one: put
a dataset's volume back with `(data-put "ct" "volume" v)`.

| Function | Arguments | Result |
|----------|-----------|--------|
| `volume.new` | dims type [box] | a volume of zeros. `dims` is `(nx ny nz)`, each from 1 to 2^20 and at most 2^40 voxels in all; `box` is `(x0 y0 z0 x1 y1 z1)`, a unit cube around the origin by default |
| `volume.from-list` | dims type values [box] | a volume of `values`, a flat list with `x` fastest |
| `volume.to-list` | v | that list |
| `volume.dims` | v | `(nx ny nz)`, ints |
| `volume.type` | v | its voxel type's name |
| `volume.box` | v | `(x0 y0 z0 x1 y1 z1)`, floats |
| `volume.set-box` | v box | sets the box, of the program's own volume as a write does; gives `v`. No voxel is copied |
| `volume.spacing` | v | the distance between voxels on each axis, three floats; 0 on an axis of one voxel |
| `volume.min`, `volume.max` | v | the least and the greatest voxel, found by reading all of them on each call. A NaN is passed over, unless it is the first voxel |
| `volume.copy` | v | an independent volume: a write to either leaves the other as it was |
| `volume.fill` | v x | sets every voxel to `x`; gives `v` |
| `volume.sample` | v x y z | the value at a point in world coordinates, a float, interpolated between the eight voxels around it. Outside the box is a `ValueError` |
| `volume.sub` | v origin dims | a new volume of `dims` voxels from voxel `origin`, each where it was in the world. Past the end is an `IndexError` |

```lisp
(set v (volume.new (list 64 64 32) "unsigned char"))
(<- v[1, 2, 3] 0xFF)
(volume.max v)                                    ;; => 255
(volume.to-list (volume.sub v (list 0 2 3) (list 3 1 1))) ;; => (0 255 0)
```

- **Memory.** A new volume's bytes, or a copy's, are checked against the allocation limit first
  (above), 16 MiB by default: 256 x 256 x 64 floats is exactly that. Raise `limits.max_alloc_bytes`
  for larger ones. A volume the program made, or copied by writing to it, counts in its measured
  heap (§7), so against `max_memory`. One it only reads does not count, nor does one a host's own
  function made (`volume.filter`, say) until the program writes to it.
- `volume.copy` copies no voxels until one of the two is written. `volume.fill` needs room for the
  volume again while it runs.
- **Time.** A voxel read or written in place costs what `nth` and `set-nth` do. What walks the
  voxels is sliced (above), a node per 256 bytes, and `to-list` and `from-list` a node per voxel.
- `(= a b)` on two volumes asks whether they are the same one. Compare voxels with
  `(= (volume.to-list a) (volume.to-list b))`.
- Forks share a volume as they share a list. A value that goes to another scheduler group takes a
  volume of its own with it.

`volume.new` and `volume.from-list` need an app, so `register_intrinsics` registers them; the rest
are in every default environment. The C++ side is `volume_value.h`.

### Module: `mesh` (8 functions)

A mesh (`(type-of m)` is `"mesh"`) is a set of arrays, each indexed by its name: `m["points"][i]`
is point `i`, a list `(x y z)`, `m["points"][i, 0]` its x, and `<-` writes either. So a geometry
algorithm can be written in the language ([CLEW.md](CLEW.md#meshes) has one).

| Array | One entry | There is one for |
|-------|-----------|------------------|
| `points` | `(x y z)`, floats | each point |
| `normals`, `colors` | 3 floats | each point |
| `tangents` | 4 floats | each point |
| `uvs`, `curvatures` | 2 floats | each point |
| `functions` | a float | each point |
| `boundary` | a bool | each point |
| `lines`, `tris`, `quads`, `tets`, `hexs` | 2, 3, 4, 4 or 8 ints, each a point's index | each element |
| `materials` | an int from 0 to 65535 | each face: the triangles, then the quads |

Any other name is a `ValueError` that lists these. An array may be empty or of another length than
the points: nothing but `mesh.merge` asks that they agree.

**Views.** `m["points"]` is a view of the array, of type `"mesh-view"`, and copies nothing. It
shows every later write to the mesh, and a write through it is one to the mesh. `(length
m["points"])` counts it. Two views are `=` when they are of the same array of the same mesh.

**Entries.** `m["points"][i]` is a new list, so changing that list leaves the mesh as it was:
after `(<- q m["points"][i])`, `(<- q[0] 1)` changes only `q`. `(<- m["points"][i][0] 1)` is
`(<- m["points"][i, 0] 1)`, and writes the mesh. An index past the end is an `IndexError`.
- A float takes an int or a float, as a voxel of a float volume does. An element's index takes an
  int that names a point the mesh has, so add the points first. Anything else is a `ValueError`:
  nothing is clamped or converted.
- `(<- m["colors"] xs)` replaces the whole array by the entries of the list `xs`; `(list)` empties
  it. `points` can't get shorter while the mesh has elements, which name them.
- A mesh a host made is not checked: its elements may name points it hasn't got. Reading one gives
  the index as it is.

**Writes are the program's own**, as a volume's are ([above](#module-volume-14-functions)). What is
copied on the first write is the array written: moving the points of a mesh read from state copies
neither its triangles nor its colors.

| Function | Arguments | Result |
|----------|-----------|--------|
| `mesh.new` | | an empty mesh |
| `mesh.add` | m name entry | adds `entry` at the end of the array; gives its index |
| `mesh.count` | m name | how many entries the array has, as `(length m[name])` |
| `mesh.fill` | m name entry | gives every point `entry`, or for `materials` every face; gives `m`. `points` and the elements can't be filled |
| `mesh.copy` | m | an independent mesh: a write to either leaves the other as it was |
| `mesh.compute-normals` | m | sets `normals`: at each point, the unit vector of the sum of its faces' normals, a triangle's weighted by its area and a quad's by half of its, as C++'s `geometry::compute_normals` does. `(0 0 1)` at a point of no face. Gives `m` |
| `mesh.extents` | m | the box of the points, `(x0 y0 z0 x1 y1 z1)`, found by reading all of them on each call. No points is a `ValueError` |
| `mesh.merge` | m other ... | adds every array of the others to `m`'s; gives `m` |

```lisp
(set m (mesh.new))
(for p (list (list 0 0 0) (list 1 0 0) (list 0 1 0)) (mesh.add m "points" p))
(mesh.add m "tris" (list 0 1 2))
(mesh.fill m "colors" (list 1 0 0))
(at (mesh.compute-normals m) "normals" 0)   ;; => (0 0 1)
(state-data-set "scene.tri" m)
```

- **`mesh.merge`** moves the others' elements to name the points where they now are. Each array of
  the points (`colors`, say) needs an entry for every point in every mesh, or none in any: otherwise
  it is a `ValueError` that names the array, since one side's colors would land on the other's
  points. `mesh.fill` the array first, or empty it. A mesh without `materials` counts as material 0.
- **What a viewer draws** is by the mesh's kind of element. A mesh whose elements the program
  writes becomes a triangle, quad, tet or hex mesh when those are the ones it has.
- **Memory.** An array made or copied is checked against the allocation limit first (above). The
  ones a program made, or copied by writing to them, count in its measured heap (§7), so against
  `max_memory`; the ones it only reads do not. `mesh.add` makes room ahead, for up to twice the
  entries, so a loop of them copies each entry a few times at most.
- **Time.** An entry read or written in place costs what `nth` and `set-nth` do. What walks an array
  is sliced (above), a node per 256 bytes, and a node an entry for `m["colors"] <- xs`.
- `(= a b)` on two meshes asks whether they are the same one. Forks, snapshots and other scheduler
  groups treat a mesh as they do a volume, and a view goes with its mesh.

`mesh.new` needs an app, so `register_intrinsics` registers it; the rest are in every default
environment. The C++ side is `mesh_value.h`.

---

## 12. Gotchas & Pitfalls

This section collects non-obvious behaviours that can bite you when
writing DSL programs, setting up state replication, or integrating
the state_exec system with C++ hosts.

### 12.1 First Write to a New Path Is Not Replicated

The `state_sync_adapter` attaches observers **lazily**.  When a node is
created (e.g. via `state-set` or `cvc::state::operator()(path).value(v)`),
the internal sequence is:

1. `valueChanged()` fires on the new node — **no observer yet**.
2. `childChanged()` fires on the parent and on every ancestor above it,
   the root's slots first (`state::emitChildChanged()`).
3. The adapter's `childChanged` handler attaches an observer on the
   new node.

Because step 1 happens before step 3, the **very first value written
to a brand-new path** is never captured by the journal and therefore
never replicated to peers.

**Workaround — seed paths before real writes:**

```cpp
// Create the node (triggers observer attachment) with a throwaway value.
root("myapp.status").value(std::string("seed"));

// Now the adapter has an observer — this write IS replicated.
root("myapp.status").value(std::string("running"));
```

In DSL code the same principle applies: call `state-set` with a
dummy value before the real write when the path has never been
accessed before, or seed the path from C++ before the program starts.

### 12.2 Duplicate-Value Writes Are Silently Dropped

`state::value(v)` guards with `if (value() == v) return *this;` and
skips the write entirely — no `valueChanged()` signal, no journal
entry, no replication:

```cpp
root("k").value(std::string("hello"));
root("k").value(std::string("hello"));  // no-op: no signal, no journal entry
```

If you need to "re-publish" the same value (e.g. to signal a peer),
either use `state::touch()` or write a distinct sentinel first.

### 12.3 Pumping Before a Peer Connects Loses Mutations

`state_cluster_shard::drain_local()` returns pending mutations **and
permanently advances the publish cursor**.  If no peer is connected
when `pump_all()` is called, the mutations are drained but never sent
— and they will **not** be re-sent on subsequent pumps.

```cpp
// BAD — peer may not be connected yet
shard.attach();
transport.start(sock, "A", "C");
root("data").value(std::string("important"));
transport.pump_all();   // drains cursor; if no peer, data is lost
```

**Fix — wait for a peer before pumping:**

```cpp
shard.attach();
transport.start(sock, "A", "C");

auto deadline = steady_clock::now() + 5s;
while (transport.connection_count() == 0 && steady_clock::now() < deadline)
    std::this_thread::sleep_for(5ms);

root("data").value(std::string("important"));
transport.pump_all();   // peer is connected — data is sent
```

### 12.4 `let` Creates a New Scope — Variables Don't Escape

`let` introduces **local bindings** that are not visible outside the
block.  To carry state across iterations, use `set`:

```lisp
;; WRONG — i is scoped to the let body; the outer i never changes
(set i 0)
(while (< i 5)
  (let ((i (+ i 1)))
    (print i)))  ;; infinite loop!

;; RIGHT — use set for loop-carried state
(set i 0)
(while (< i 5)
  (begin
    (print i)
    (set i (+ i 1))))
```

### 12.5 All State Values Are Strings

The state tree stores everything as `std::string`.  `state-set`
turns a non-string argument into text (§5), and `state-get` always
returns a string.  Convert explicitly for numeric work:

```lisp
(state-set "counter" (str 42))
(set raw (state-get "counter"))   ;; raw is "42" (string)
(set n (int raw))                  ;; n is 42 (integer)
(if (> n 40) "big" "small")       ;; => "big"
```

### 12.6 Generators Are Single-Use

A generator can be iterated **exactly once**.  After exhaustion,
`next` returns `nil` and `for` produces no values:

```lisp
(set g (range 3))
(collect g)        ;; => (0 1 2)
(collect g)        ;; => ()  — already exhausted

;; To reuse, wrap in a factory
(defun make-range () (range 3))
(collect (make-range))   ;; => (0 1 2)
(collect (make-range))   ;; => (0 1 2)
```

### 12.7 `msg-recv` Suspends the Process

`msg-recv` is a **blocking** intrinsic.  If no message is available,
the calling process enters `waiting` status and yields to the
scheduler.  In a single-process program with no external sender this
creates a deadlock:

```lisp
;; DEADLOCK — nothing else is running to send a message
(msg-recv "work.queue")
```

Always pair with a producer (another spawned process or the host)
or check `msg-pending` first.

A host's `run()` waits on purpose: a C++ host or pycvc may `post_message` or
`post_control` from another thread, so an unbounded synchronous `run()` keeps
waiting for that or for `stop()`, asleep
([How the Schedulers Pick, Wait and Forget](#how-the-schedulers-pick-wait-and-forget)).
`cvc exec` has no other thread, so nothing outside can ever send. It runs with a
step bound it never reaches, which ends the run once only processes waiting with
no time limit are left. It then says on stderr which process waits for what
(`cvc exec: process 1 waits for msg nobody, and nothing can wake it`), and exits
with status 1 if the script's own process is one of them. A forked child that
fails is said too, as `cvc exec: process 2 failed: RuntimeError: ...`. A child
killed by a limit is said the same way, but a kill the program asked for with
`(kill pid)` is not, nor the end of a process `(snapshot pid #t)` moved (its
exit error is `moved`). Neither changes the exit status. Before this, a child
that failed before it sent left its parent waiting for good, with nothing said.

### 12.8 `sleep` Granularity Depends on the Scheduler Tick

`sleep` records a wake-up time and suspends the process.  The process
resumes on the **next `step()` after** the duration expires.  If the
host calls `step()` infrequently (e.g. a pump loop with a 50 ms
sleep), the effective granularity is limited by that polling interval,
not by the requested duration.

A host that pumps with `sync_run()` alone never wakes a sleeper when nothing
else is runnable: `sync_run()` only steps while `has_runnable()` is true, and
sleepers are woken inside `step()`. A per-frame pump must therefore call
`sync_step()` unconditionally, after `drain_ingress()` (which delivers
cross-thread `post_message` values) and `wake_awaiting()`, and before
`sync_run()`. `cvc::pump_exec_frame()` (`cvc/core/async_lane.h`) does this
in the right order.

### 12.9 `break` Exits Only the Innermost Loop

`break` targets the nearest enclosing `while` or `for`.  There is no
labelled-break or "break N".  To exit an outer loop from an inner
one, set a flag and check it in the outer condition:

```lisp
(set done false)
(for i (range 10)
  (if done nil
    (for j (range 10)
      (if (= j 3)
        (begin (set done true) (break nil))
        nil))))
```

### 12.10 Fork-Based IPC Tests and Socket Cleanup

Tests using `fork()` with `state_transport_ipc` create Unix domain
socket files in `/tmp`.  If a test is killed before cleanup, stale
socket files cause "address already in use" on the next run.  Use
unique socket paths (incorporating PID or a UUID) and
`std::filesystem::remove()` in both setup and teardown.

### 12.11 `<-` Binds Locally; `<<-` Doesn't Reach a Global From the Top Level

`(<- x v)` is `(set x v)`: inside a function it makes a local `x`, and the global keeps its
value. To change a variable of an enclosing scope from a function, use `(<<- x v)`:

```lisp
(<- calls 0)
(defun bump () (<- calls (+ calls 1)))   ; a local calls: the global stays 0
(defun bump () (<<- calls (+ calls 1)))  ; the global calls
```

`<<-` starts one scope out, so at the top level of a program a global is not "enclosing" and
`(<<- calls 1)` there is a `NameError`. Use `<-` at the top level.

### 12.12 `ref` Reads a Copy

`(ref "a.b")` returns the node's value, not the node. Changing what it returned changes nothing
in the tree, so `<-` refuses a place built on a read, such as `(<- (nth (ref "t.l") 0) 1)`.
Read the value into a name, change it, and write it back with `<-`.

`(ref ...)` and `(state-get ...)` read the same node differently. `state-get` returns the text
(`"10"`), and `ref` returns the value its type says (`10` for an `int` node). A node that
`state-set` wrote is a `std::string` node, so `ref` returns its text too, and so does `@path`,
which is `ref`: after `(state-set "count" 1)`, `@count` is `"1"`, not `1`.

---

## 13. Architecture Reference

```
┌─────────────────────────────────────────────────────────────────┐
│                        DSL Programs                             │
│  (defun fib (n) (if (<= n 1) n (+ (fib (- n 1)) (fib ...))))  │
├─────────────────────────────────────────────────────────────────┤
│  parser.h        → value_t AST                                 │
│  builtins.h      → +,-,*,/,list,dict,str,...                   │
│  stdlib.h        → string.*,bytes.*,math.*,collections.*       │
│  volume_value.h  → volume.*, v[x, y, z]                        │
│  mesh_value.h    → mesh.*, m["points"][i]                      │
├─────────────────────────────────────────────────────────────────┤
│  evaluator.h              → sync recursive (local only)        │
│  stackless_evaluator.h    → sync stackless (serializable)      │
│  async_evaluator.h        → async recursive (local only)       │
│  async_stackless_evaluator.h → async stackless (cluster-ready) │
├─────────────────────────────────────────────────────────────────┤
│  process.h         → pid, uid/gid, status, limits, state       │
│  scheduler.h       → execute, run, step, pause, fork, signals  │
│  async_scheduler.h → async variant of scheduler                │
│  memory_tracker.h  → per-process byte tracking                 │
├─────────────────────────────────────────────────────────────────┤
│  intrinsics.h      → state-get/set, spawn, fork, ps, msg-send,  │
│                       msg-recv, msg-pending, sleep               │
│  resource_policy.h → cluster-wide resource constraints         │
├─────────────────────────────────────────────────────────────────┤
│  exec_coordinator.h → leader election, submit, migrate, admin  │
├─────────────────────────────────────────────────────────────────┤
│  state_value_codec.h   → value_t ↔ cvc::state snapshots       │
│  task.h                → C++20 coroutine support               │
├─────────────────────────────────────────────────────────────────┤
│  cvc::state            → hierarchical state tree               │
│  state_message_bus     → pub/sub message routing               │
│  state_cluster_shard   → cluster replication + consensus       │
└─────────────────────────────────────────────────────────────────┘
```

### Component Relationships

- **Parser** produces `value_t` ASTs consumed by all evaluators
- **Evaluators** execute ASTs in `environment` scopes; the stackless
  variants expose `evaluator_state` for serialization and migration
- **Scheduler** wraps `stackless_evaluator` and manages process lifecycle
- **Intrinsics** bridge DSL code to C++ APIs (state tree, scheduler, etc.)
- **exec_coordinator** sits above the scheduler and provides distributed
  services via `state_message_bus`
- **state_value_codec** writes values, evaluator states and processes into `cvc::state`
  subtrees and reads them back: a scheduler's `snapshot()` and `restore()`. Coordinator
  migration does not use it yet (section 9)

### Header Dependency Graph

```
types.h ← parser.h ← builtins.h ← evaluator.h
                                  ← stackless_evaluator.h
                                  ← state_value_codec.h
                   ← process.h   ← scheduler.h ← async_scheduler.h
                                  ← intrinsics.h
                                  ← exec_coordinator.h
              task.h ← async_evaluator.h
                     ← async_stackless_evaluator.h
         resource_policy.h ← exec_coordinator.h
              stdlib.h ← builtins.cpp (the shared stdlib scope)
         memory_tracker.h ← scheduler.h
```

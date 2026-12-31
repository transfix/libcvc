# state_exec Grammar

This is the formal grammar of the state_exec s-expression language: the text that
`cvc::state_exec::parse()` and `parse_all()` read (`inc/cvc/state/state_exec/parser.h`). Ariadne
`.ari` documents embed it in `init`, `on`, `bind` and `*_when` fields.

**Status: target grammar.** The parser in `src/cvc/state/state_exec/parser.cpp` is still the
hand-written one, now with the nesting limit and its [settings](#parser-settings) (P1b). It
moves onto this grammar in phases (P2 to P4, see
[Changes from the pre-grammar parser](#changes-from-the-pre-grammar-parser)). Until then it differs
from this document exactly where that table says. `state_exec_grammar_test` checks both sides:
cases for landed phases must hold, and cases for pending phases must still differ.

From P2 on, the parser is built from this declaration. Each production below becomes a
[PEGTL](https://github.com/taocpp/PEGTL) rule with the same name in
`src/cvc/state/state_exec/grammar.h`, and `state_exec_grammar_test` checks that the names match.

The same data can also be written as [clew](#clew), with lines and indentation in place of most
parentheses. [docs/CLEW.md](CLEW.md) is the guide for writing it. The [Clew](#clew) section below
is its reference.

## Notation

The grammar uses the [W3C EBNF notation](https://www.w3.org/TR/xml/#sec-notation): `::=` defines
a production, `|` separates alternatives, `?` `*` `+` are optional, zero-or-more and one-or-more,
`A - B` matches what `A` matches unless `B` also matches it, `'…'` and `"…"` are literal text,
`[…]` is a character class, and `#xN` is the Unicode code point N.

The input is the sequence of Unicode scalar values decoded from UTF-8. Bytes that are not
well-formed UTF-8 match nothing, so they are a parse error.

Choices are ordered and matching is greedy, as in a PEG. The prose sections below state the
few places where that matters.

## Grammar

```ebnf
/* Whole inputs. parse_all() reads a program; parse() reads a single_datum. */
program        ::= bom? atmosphere* (datum atmosphere*)*
single_datum   ::= bom? atmosphere* (datum atmosphere*)?

/* Data */
datum          ::= primary (index | step)* | tilde | prefix_step
primary        ::= list | group | quoted | state_ref | text_literal | bytes_literal | atom
list           ::= '(' atmosphere* (datum atmosphere*)* ')'
quoted         ::= "'" atmosphere* (primary | tilde)
state_ref      ::= '@' (text_literal | list | quoted | state_ref | path)  /* no atmosphere */
path           ::= token | (token '.')? group ('.' (group | token))*  /* no atmosphere; see below */
tilde          ::= '~' datum                     /* no atmosphere: `~ x` is the symbol ~, then x */
index          ::= '[' part (',' part)* ']'      /* no atmosphere before the `[` */
step           ::= '++' | '--'      /* x++: no atmosphere before it, no constituent after it */
prefix_step    ::= ('++' | '--') datum           /* ++x: see "Increment and decrement" */
group          ::= '{' part '}'
part           ::= atmosphere* datum (atmosphere* datum)* atmosphere*
                   /* its items read as a clew line's: one, a call, or infix (see "Infix") */

/* Source characters and atmosphere */
bom            ::= #xFEFF
scalar_value   ::= [#x0-#xD7FF] | [#xE000-#x10FFFF]
source_char    ::= scalar_value - (control | bidi_control | #xFEFF)
control        ::= [#x0-#x8] | [#xE-#x1F] | [#x7F-#x84] | [#x86-#x9F]
bidi_control   ::= #x61C | [#x202A-#x202E] | [#x2066-#x2069]
atmosphere     ::= whitespace | line_comment
whitespace     ::= [#x9-#xD] | #x20 | #x85 | #x200E | #x200F | #x2028 | #x2029
other_space    ::= #xA0 | #x1680 | [#x2000-#x200A] | #x202F | #x205F | #x3000
line_comment   ::= ';' (source_char - line_end)*
line_end       ::= #xA | #xD

/* Atoms: the longest run of constituents, then classified (see "Atoms") */
atom           ::= boolean | nil | number | symbol
token          ::= (constituent - '@') constituent*
constituent    ::= source_char - (whitespace | other_space | delimiter | reserved)
delimiter      ::= #x22 | #x27 | #x28 | #x29 | #x2C | #x3B | #x5B | #x5D | #x7B | #x7D
                   /* " ' ( ) , ; [ ] { } */
reserved       ::= #x5C | #x60                                           /* \ ` */
boolean        ::= '#t' | 'true' | '#f' | 'false'
nil            ::= 'nil'
number         ::= integer | decimal_float | float_special
integer        ::= sign? (dec_integer | radix_integer)
dec_integer    ::= '0' | [1-9] ('_'? [0-9])*
radix_integer  ::= ('0x' | '0X' | '#x' | '#X') hex_digits
                 | ('0o' | '0O' | '#o' | '#O') oct_digits
                 | ('0b' | '0B' | '#b' | '#B') bin_digits
sign           ::= '+' | '-'
dec_digits     ::= [0-9] ('_'? [0-9])*
hex_digits     ::= hex ('_'? hex)*
oct_digits     ::= [0-7] ('_'? [0-7])*
bin_digits     ::= [0-1] ('_'? [0-1])*
hex            ::= [0-9A-Fa-f]
decimal_float  ::= sign? ( dec_digits '.' dec_digits? exponent?
                         | '.' dec_digits exponent?
                         | dec_digits exponent )
exponent       ::= [eE] sign? dec_digits
float_special  ::= '+inf.0' | '-inf.0' | '+nan.0' | '-nan.0'
radix_prefixed ::= sign? [0#] [xXoObB] constituent*
leading_zero   ::= sign? '0' [0-9]+
symbol         ::= token - (boolean | nil | number | radix_prefixed | leading_zero)

/* Text strings */
text_literal   ::= text_string | raw_text
text_string    ::= '"' (string_char | text_escape)* '"'
string_char    ::= source_char - (#x22 | #x5C)
text_escape    ::= '\' (simple_escape | octal_escape | hex_escape | unicode_escape)
simple_escape  ::= [abfnrtv] | #x22 | #x5C
octal_escape   ::= [0-7] ([0-7] [0-7]?)?
hex_escape     ::= 'x' hex hex
unicode_escape ::= 'u' hex hex hex hex
                 | 'u{' hex (hex (hex (hex (hex hex?)?)?)?)? '}'
raw_text       ::= 'r' raw_body
raw_body       ::= '"' raw_char* '"'
                 | hash_fence '"' raw_char* '"' hash_fence
hash_fence     ::= '#'+
raw_char       ::= source_char

/* Byte strings */
bytes_literal  ::= byte_string | raw_bytes
byte_string    ::= 'b"' (string_char | byte_escape)* '"'
byte_escape    ::= '\' (simple_escape | octal_escape | hex_escape)
raw_bytes      ::= 'br' raw_body
```

## Source text

- **Encoding.** Source is UTF-8. A malformed byte sequence, an overlong form or an encoded
  surrogate is an error. One leading U+FEFF (a byte-order mark) is skipped; U+FEFF anywhere else
  is an error.
- **Forbidden characters.** Outside of escapes, these may not appear anywhere, including strings
  and comments:
  - C0 controls other than TAB, LF, VT, FF and CR;
  - DEL;
  - C1 controls other than NEL;
  - the bidirectional embedding, override and isolate controls U+202A–U+202E and
    U+2066–U+2069, plus U+061C. This is the "Trojan Source" defence (CVE-2021-42574): these
    characters can make source text display in a different order from the order it parses in.
    Write them as `\u{202E}` and so on when a string needs one.
- **Whitespace** is Unicode Pattern_White_Space: TAB, LF, VT, FF, CR, space, NEL, U+200E,
  U+200F, U+2028 and U+2029. The other Unicode spaces (`other_space`: NBSP, U+3000 and so on) are
  allowed inside strings and comments, but between tokens they are an error rather than a silent
  separator, because they look like a space and are not one.
- **Comments** run from `;` to the end of the line. LF and CR both end a line.
- **Positions.** `parse_error::line()` and `col()` are 1-based, and point at the character where
  the error was found, such as the non-hex character in `"\x4"`. A new line starts after LF,
  after CR, and once after CRLF. Columns count code points, not bytes.
- **Nesting.** Lists and quotes may nest at most `max_depth` levels, 100000 by default.
  - `(a (b (c)))` is three levels, and `'x` counts as one, since it reads as `(quote x)`.
  - The parser is stackless. Open lists and quotes live on a heap stack, not on the native
    stack, so no input depth can overflow it.
  - So is the code that walks the data afterwards: freeing, printing, comparing, copying, macro
    expansion, the snapshot codec and the Ariadne channel lint. Each is tested 100000 levels
    deep on a 64 KiB stack (the default stack of a wasm build). Values crossing into Python go
    through pycvc's converter, which has its own depth limit.
  - The default was 256 while some of that code still recursed. It is now a bound on runaway
    input, not a guard for the native stack. Real scripts nest far less: the deepest in the
    corpus is 13 levels, and the median is 2.
  - The limit is a parser setting. Like state_exec's other settings, it lives on the state tree;
    see [Parser settings](#parser-settings).

## Parser settings

The parser's settings live on the state tree, next to the scheduler's (`state_exec.defaults.*`
and `state_exec.schedulers.<id>.*`, see `scheduler::load_settings()`). Each setting resolves in
this order:

1. `state_exec.schedulers.<id>.parser.<key>`, for a scheduler that has an id;
2. `state_exec.defaults.parser.<key>`, for everything on that tree;
3. the built-in default.

A value that is missing, empty, not a non-negative integer or out of range is skipped, and the
next one in the order applies. `max_depth` must also be positive.

| Key | Meaning | Default |
|---|---|---|
| `max_depth` | how many lists and quotes may nest | 100000 |
| `step_tokens` | 0: a scheduler parses a submitted script all at once, when it is submitted. N: it parses the script inside the new process, N tokens per step (see [Reading inside the scheduler](#reading-inside-the-scheduler)) | 0; **1024** for the app's exec scheduler and pycvc's `Exec` |

Who reads them:

- **`scheduler`** resolves them in `load_settings()`, like `max_pending_messages`. It publishes
  the effective values under `state_exec.schedulers.<id>.parser.*` and uses them for every
  script submitted to it afterwards.
- **`async_scheduler`** has no settings loader. It reads `state_exec.defaults.parser.*` from its
  watch root each time a script is submitted. Keys that aren't set fall back to the scheduler's
  own defaults (`set_parser_defaults()`), which are the built-in ones unless the host changes
  them.
  - **libcvc's own hosts all use `async_scheduler::host_parser_defaults()`** (`step_tokens` =
    1024), so a script behaves the same in each:
    - the app's exec scheduler (`app::exec_scheduler()`, which runs Ariadne's actions and
      residents);
    - pycvc's `Exec`, on its private scheduler. That scheduler watches the same app tree, so the
      same keys override both.
  - **Why 1024:** every script in the corpus fits in one slice (the largest is 159 tokens, and
    `.ari` scripts are at most 24). So a normal action pays one extra step out of its 5000. A
    slice costs about 80 µs at the parser's measured ~80 ns per token, so a pathologically large
    script is spread over steps and frames instead of stalling a drain.
  - pycvc's `Exec.run()` raises a `RuntimeError` carrying the parse error either way: from the
    killed process's exit error, or straight from `execute()` when the tree sets
    `step_tokens` = 0.
- **Ariadne** reads `state_exec.defaults.parser.*` from the app's tree when it compiles a
  predicate.
- **Code without a state tree** (a standalone evaluator, the `.ari` channel lint) uses the
  built-in defaults, or passes `parse_options` to `parse()` and `parse_all()` explicitly.
  `parse_options_from_state()` does the resolution above for any host that has a tree.

### Reading inside the scheduler

The parser is stackless and resumable. Its whole state is an input position plus a heap stack
of open lists and quotes, and `parser::read(out, budget)` stops after `budget` tokens. So a
scheduler can parse a script the same way it evaluates one: a slice per step. With
`parser.step_tokens` = N:

- **Submitting.** `execute(script)` returns at once. The new process starts in a reading phase.
  Each of its scheduler steps reads N more tokens (parens, quotes, atoms, strings). The step
  after the last token sets up evaluation, exactly as parsing at submit would have, and
  evaluation steps follow.
- **Budgets.** Reading steps are process steps. They count against `max_steps` and `max_time`,
  and they interleave with other processes. A huge script costs its own process's budget instead
  of stalling the scheduler before the process exists.
- **Errors.** A syntax error surfaces where a runtime error would. The async scheduler kills the
  process, with the parse error as its exit error. The sync scheduler throws it from `step()` or
  `run()`. With step_tokens = 0, `execute()` throws it, as before. Ariadne reports a killed
  action or resident with its exit error ("ari: on: action program did not complete: …",
  "ari: on_tick: resident [...] stopped: …").
- **Signals and watch events** wait until the script is read, because their handlers run on the
  evaluation stack.
- **Snapshots.** A process snapshotted while reading stores its source and parser settings. After
  a restore it reads the script again from the start.

### Deep data on the executor

Walking a nested value no longer recurses on the native stack: freeing, printing (`to_string`),
comparing (`values_equal`), copying (`state-data-get`), macro expansion and the snapshot codec
keep their work on the heap. That work is still proportional to the value's size, so a scheduler
can run it the way it reads a script: a slice per step, counted against the process's budget.

The setting is `data.step_nodes`, resolved like the parser's (`state_exec.schedulers.<id>.data.step_nodes`,
then `state_exec.defaults.data.step_nodes`, then the scheduler's built-in default;
`data_options_from_state()`):

| Key | Meaning | Default |
|---|---|---|
| `step_nodes` | 0: deep-data work runs whole, inside the step that needs it. N: a step does at most N nodes of it; the rest runs N per step in the steps after | 0; **1024** for the app's exec scheduler and pycvc's `Exec` |

A node is an element visited: a list element or a dict entry walked, or an element freed. With
`step_nodes` = N:

- **Native calls.** `=`, `!=`, `str`, `str-concat`, `str-fmt`, `print`, `json-parse`, `json-encode`,
  `state-data-get`, `state-json`, `state-from-json`, `state-set-tree` and `state-set` of a list
  or dict (printed into the node) hand their walk to
  the evaluator (`run_data_job`). It does one slice inside the call's step; if the walk isn't
  done, the call's frame waits and the following steps are **data steps** that each run N more
  nodes. The step that finishes it completes the call. A walk under N nodes finishes in the
  call's own step, so ordinary programs take no extra steps.
- **Macro expansion** works the same way, before the expansion is evaluated.
- **Freeing.** Last owners dropped during a step (a list, dict, closure, generator or scope)
  go to the process's release backlog instead of being freed on the spot. The step frees up to
  what is left of its N nodes at its end. If more is left, the next steps are data steps that
  only free, and evaluation resumes once the backlog is empty.
- **Budgets.** Data steps are process steps. They count against `max_steps` and `max_time`, and
  other processes run between them.
- **Signals and watch events** wait while a walk is pending, because the walk's call frame is
  on top of the evaluation stack.
- **Function calls.** A job can stop for a call of a function (`collections.map`, `filter`,
  `reduce`, and `apply`/`send` through `call_function()`), and the evaluator makes it. A native
  function is called inside the step: by the native call the step applies, if the job is its own,
  and otherwise by the evaluator in a data step (see "Native call nesting"). A DSL function runs
  as frames above the waiting call, in eval steps; `return` and `break` in it unwind no further
  than that call. The job goes on in the data step after the function returns. Such a job waits
  on the evaluator even with `step_nodes` = 0.
- **Snapshots** keep `step_nodes` but not a walk in flight: after a restore, the waiting call
  or macro expansion runs again. The frames of a DSL function it was calling are left out.
- **Values changed between slices.** A walk holds the lists and dicts it walks by owning
  pointer and reads them by index, checking bounds at every node. A change between two slices
  (by another process) changes the answer, never memory safety.

The stdlib's materializers are jobs too: `string.split`/`join`/`replace`/`encode`,
`bytes.slice`/`concat`/`decode` and all of `collections.*`. A string function counts a node per
256 bytes it scans or copies (developer guide §11, "Sliced work").

Measured per node (MSVC Release, `state_exec_bench_test` `DataWalkThroughput`): ~45 ns to free,
~70 ns to print, ~250 ns to compare and ~380 ns to copy. So a 1024-node slice costs 0.05-0.4 ms.
The stdlib jobs (`StdlibJobThroughput`) cost 5-20 ns a node for elements and 200-370 ns for a
256-byte copy.

**Snapshots of closures.** The codec writes each scope a value's closures capture once, in an
`__envs__` table under the snapshot node, and a closure refers to its scope's entry. A function
that `defun` bound in the scope it captures is no cycle, and closures that share a scope share
it again when decoded. Older snapshots, with each closure's scope chain written inside it, still
decode.

### Native call nesting

Some native functions call other functions themselves: `apply`, `send`, a class constructor
running `init`, an inherited `init` running its superclass's, and the stdlib jobs
(`collections.map` and friends). Inside a running program they nest at most one level on the
native stack. The native function the evaluator applies may call a native function itself
(`apply` calling `+`), but a native call asked for by that function, or from anywhere deeper, is
the evaluator's: it makes the call at its own level, in a data step (`call_function`,
`run_data_job`).

- **Runaways are loops.** `(apply apply L)` with `L` containing itself, `send` re-sending through
  itself, or a class whose `init` is its own constructor is a sequence of steps. `max_steps` and
  `max_time` stop it as they stop `(while t nil)`, at the same step on every platform and stack
  size.
- **Long chains finish.** `apply` applied 10000 levels deep, or a chain of 10000 classes that
  inherit `init`, runs on any stack.
- **Inherited `init` and `finalize`** look up the chain of classes that inherit them too, 64
  classes a call (`kInheritedHops`), to the first class that defines one, and call that. A
  constructor does the same, and with no class defining `init` it calls nothing. A longer chain,
  or one that loops, goes on as calls.
- **Space.** A call whose value is its caller's, unchanged (`apply`, `send`, an inherited
  `init`), hands its place to the call it makes, so a chain of them runs in constant space. A
  call with more to do after its callee (a constructor returns the instance once `init` is done)
  waits, a link of pending work per level, like a function that calls itself before doing
  anything else. Pending work and what its jobs hold count toward the process's measured heap,
  so `max_memory` stops such a chain too.
- **Cost.** A call the evaluator makes costs about 300 ns more than one made directly (MSVC
  Release, `state_exec_bench_test` `NativeCallThroughput`). The one direct level keeps `apply`
  and `send` at their old cost, and only a native call two levels down pays it. Constructing a
  class that inherits `init` costs less than it did, since the chain is looked up, not called.

What still nests is a **level**:

- the one call above, made by the step's own native call;
- a generator advancing, which steps an evaluator of its own (generators of generators nest a
  level apiece);
- a native function calling another from C++ where no program is running: a host calling a
  native function directly, or a job run to completion (`run_to_completion`).

A level is refused with an error ("native calls nested too deeply") past 256 levels
(`kMaxNativeNesting`), or when less of the thread's native stack is left than
`kNativeStackReserve`: 128 KiB on Windows, where a catch block runs before the frames above it
unwind, and 32 KiB elsewhere. Levels cost from about 0.5 KiB (`apply`) to a few KiB (a generator)
in a release build.

DSL functions are not levels, and neither are class methods. A method is a closure in its class's
dict, taking `self` first. `send`, `super` and a constructor's `init` call it through the
evaluator (`call_function`), so its body runs as frames of the calling process: on the heap, a
step at a time, against the process's budget.

**Generators.** A DSL generator's body runs on an evaluator of its own, but `next`, `collect` and
`for` advance it as a job (`make_generator_job`). Each step of its body, or each value of a native
generator like `range`, is a deep-data node. So with `data.step_nodes` = N, the body runs N
steps per process step, in data steps, against `max_steps` and `max_time`. A generator's own
deep-data work slices the same way.

### Budget by kind

Each process's steps are split by what they were spent on (`step_kind`):

- **read**: reading the script (`parser.step_tokens`);
- **data**: deep-data steps (`data.step_nodes`);
- **eval**: evaluating code.

`process_info` carries `read_steps`, `eval_steps`, `data_steps` (they add up to `step_count`),
`data_nodes` (deep-data nodes, whichever steps did them), and `read_time`, `eval_time`,
`data_time`. The times are the seconds of the steps a scheduler ran, charged to each step's kind.
`inspect` reports them for any pid, and `(budget-usage)` reports them, with `steps`, for the
running process.

## Data

| Production | Value (`value_t` alternative) |
|---|---|
| `list` | `list_ptr` of the elements; `()` is an empty list |
| `quoted` | the two-element list `(quote datum)` |
| `state_ref` | the list `(ref path)`: after a token, the token's text as a string; with `{ }` segments, `(ref seg ...)`; otherwise the datum ([State references](#state-references)) |
| `index` | `(at x i ...)`: the datum it follows, then each `part` ([Indexing](#indexing-and-groups)) |
| `group`, `part` | one datum is that datum; several are a list of them, a call ([Indexing](#indexing-and-groups)) |
| `tilde` | the two-element list `(~ datum)` |
| `text_string`, `raw_text` | `std::string` holding UTF-8 text |
| `byte_string`, `raw_bytes` | `bytes_value` |
| `boolean` | `bool`: `#t` and `true` are true, `#f` and `false` false |
| `nil` | nil (`std::monostate`): no value. It is not false, though a condition takes it as false |
| `integer` | `int64_t` |
| `decimal_float`, `float_special` | `double` |
| `symbol` | `symbol` |

`parse_all()` returns one value per top-level datum. `parse()` returns the one datum. It returns
nil for input that holds only atmosphere, and anything after the datum is an error.

## Atoms

An atom is the longest run of constituents (`token`). A token can't start with `@`: there, `@`
starts a [state reference](#state-references). Nor with a `~` that touches what follows it:
`~x` is [`(~ x)`](#indexing-and-groups), while a lone `~` is a symbol. The whole token is then
classified, in this order:

1. `#t`, `true`, `#f` and `false` are `boolean`. `nil` is `nil`.
2. A token that matches `number` exactly is a number.
3. A token that matches `radix_prefixed` but is not a valid `integer` is an error, for example
   `0x1G`, `0b102`, `#xyz` or `0x`. A typo in a hex literal is reported, not read as a symbol.
   So is a `leading_zero` token such as `017` or `00`: C reads `017` as octal, so it is refused
   rather than read as 17.
4. Every other token is a `symbol`. That includes `+`, `-`, `..`, `...`, `->`, `1+`, `#foo`, `inf`,
   `nan`, and C's operators `<<`, `>>`, `&`, `|`, `^`, `~`, `==`, `&&` and `||`.

**Symbols** may use any character except whitespace, `other_space`, the delimiters
`" ' ( ) , ; [ ] { }`, the reserved characters, controls and bidi controls, and can't start with
`@` (`a@b` is a symbol) or with `~` and more (`a~b` is a symbol, `~b` is `(~ b)`). So `λ`, `→`, `café`, `日本語` and emoji
(including ZWJ sequences and variation selectors) are all symbol characters. Symbols are not
normalized, so a composed and a decomposed `é` are different symbols. That matches the raw-bytes
policy for strings and keys in UNICODE_SUPPORT_ROADMAP.md (SE-4). The grammar does not check
confusable or default-ignorable characters (U+200B and the like) in symbols.

**Reserved characters** `` \ ` `` are errors outside strings and comments. They are kept free
for quasiquote (`` ` ``). `[ ]`, `{ }` and `,` were reserved too, for vector and dict literals
and unquote; `|` was, for quoted symbols (`|…|`). Joe gave them to indexing, groups and C's
operators on 2026-12-20 ([Indexing](#indexing-and-groups)). `,` is still an error outside `[ ]`.

**Numbers.**

| Form | Examples | Value |
|---|---|---|
| decimal integer | `42`, `-7`, `+5`, `0`, `1_000_000` | `int64_t` |
| hex, octal, binary integer | `0x1F`, `#x1f`, `-0x10`, `0o17`, `#o17`, `0b1011`, `#b1011`, `0xFFFF_FFFF` | `int64_t` |
| float | `1.5`, `1.`, `.5`, `1e3`, `-2.5E-3`, `6.022_140e23` | `double` |
| special float | `+inf.0`, `-inf.0`, `+nan.0`, `-nan.0` | `double` |

- `_` may separate digits, one at a time, never at the start or end of a digit run.
- The sign goes before any radix prefix: `-0x10`, not `0x-10`.
- A decimal integer doesn't start with `0`, other than `0` itself: `017` is an error. Octal is
  `0o17` (Joe, 2026-12-20), so C's `017` (fifteen) can't be read as seventeen by mistake.
- A decimal integer must fit in `int64_t`, from -9223372036854775808 to 9223372036854775807.
  Overflow is an error, not a silent conversion to `double`.
- A hex, octal or binary integer is a 64-bit pattern, as in Java: `0xFFFFFFFFFFFFFFFF` is -1 and
  `0x8000000000000000` is the smallest int, so a mask for the bit operators can be written as one.
  With a `-` the digits are at most 2^63. More than 64 bits is an error.
- Floats are read locale-independently and correctly rounded. A float too large for a `double`
  (`1e999`) is an error. One too small rounds to zero or to a subnormal.
- There are no hex floats, rationals or complex numbers.

## Strings

A **text string** (`"…"`) is UTF-8 text. Any source character may appear in it except `"` and
`\`, including raw line breaks. A string can span lines. Escapes:

| Escape | Meaning in a text string | Meaning in a byte string |
|---|---|---|
| `\n` `\t` `\r` | LF, TAB, CR | the same bytes |
| `\a` `\b` `\f` `\v` | BEL, BS, FF, VT | the same bytes |
| `\"` `\\` | `"` and `\` | the same bytes |
| `\N`, `\NN`, `\NNN` (octal, longest match) | code point 0–0o777; `\0` is NUL | byte 0–0o377; larger is an error |
| `\xNN` (exactly two hex digits) | code point U+0000–U+00FF | byte 0x00–0xFF |
| `\uXXXX` (exactly four) or `\u{X…}` (one to six) | that code point | not allowed |

- Any other character after `\` is an error.
- A `\u` escape that names a surrogate (U+D800–U+DFFF) or a value above U+10FFFF is an error.
- Escaped code points are stored UTF-8 encoded. So `"\xe9"`, `"é"` and `"\351"` are all the
  one-character string `é`.

A **byte string** (`b"…"`) is a `bytes_value`. A non-ASCII source character contributes its
UTF-8 encoding, so `b"é"` is the two bytes C3 A9.

A **raw string** (`r"…"`) or **raw byte string** (`br"…"`) processes no escapes: every character
between the quotes is taken as written, backslashes included. To put `"` in a raw string, fence
it with one or more `#`: `r#"say "hi""#`. The string ends at the first `"` followed by as many `#`
as opened it, so `r##"a"#b"##` is `a"#b`.

**Prefixes.** `b`, `r` and `br` start a literal only at the start of a datum and only when
touching the quote, or the `#` fence of a raw string. `ab"x"` is the symbol `ab` followed by the
string `x`, and `r#foo` is a symbol. Once a datum starts with `b"`, `r"`, `br"` or a prefix,
hashes and `"`, it is a string literal, and leaving it unterminated is an error.

## State references

`@` at the start of a datum reads a state node. It is shorthand for `ref`, the typed state read
(STATE_EXEC_DEVELOPER_GUIDE.md,
[Places](STATE_EXEC_DEVELOPER_GUIDE.md#places-----and-ref)):

| Text | Reads as |
|---|---|
| `@ui.page` | `(ref "ui.page")` |
| `@t.row.{i}` | `(ref "t.row" i)`: a segment in braces is a value, a variable or any expression |
| `@t.{@cur.k}.v` | `(ref "t" (ref "cur.k") "v")`: segments nest, and text after `}` is a segment too |
| `@{p}` | `(ref p)`: the node whose path is the variable `p` |
| `@"a path"` | `(ref "a path")`, for a path that isn't one token |
| `@(f x)` | `(ref (f x))`, a computed path |
| `@'x` | `(ref (quote x))` |
| `@@p` | `(ref (ref "p"))`: the node whose path is node `p`'s value |

- After `@`, a token is a path: its text, taken verbatim and never classified. `@42` is
  `(ref "42")`, and `@nil` is `(ref "nil")`. The token ends where any token ends, so `@a(b)` is
  `(ref "a")` followed by `(b)`.
- `@` is a constituent inside a token, as it always was: `a@b` is a symbol, and `@a@b` is
  `(ref "a@b")`. A symbol whose name starts with `@` can now only be made at run time.
  `state_exec_grammar_dump.h` writes it `|@x|`.
- `@` takes the datum right after it. Before atmosphere, a `)` or the end of the input, it is a
  `parse_error` at the `@`: `` @ needs a path after it: @name, @"a path" or @(expr) ``. A quote,
  by contrast, may be separated from its datum.
- `(ref seg ...)` is the form under the shorthand, and the way to join segments:
  `(ref table "offset")`. A path held in a variable is `@{p}` or `(ref p)`, since `@p` is the
  path `"p"`.
- **Segments in braces** (Joe, 2026-12-20). A `{` right after the `@`, or after a `.` in the
  path, holds one segment: what is in it reads as a [part](#indexing-and-groups), so `{i}` is
  `i` and `{+ i 1}` is `(+ i 1)`. It may span lines, and nest. The text between braces is one
  string segment each, its own dots kept and the `.` before or after a brace dropped: `@a.b.{i}.c.d`
  is `(ref "a.b" i "c.d")`. `ref` joins the evaluated segments with `.`, a string as it is and an
  int as its digits. A `{` that follows a token without a `.` (`@a{i}`), a path that ends with
  `.` after a brace, and a `{` after `.` outside an `@` path are errors.
- `@x` is one level of nesting, as `'x` is, so it counts against `max_depth`.
- With `parse_options::coverage` set, the list `@` makes starts at the `@`.
- `@x` reads what `ref` reads. A node is typed by its writes: one written by `state-set` is text,
  so after `(state-set "n" 1)`, `@n` is `"1"`. After `(<- @n 1)` it is `1`.
- Where a form or a built-in wants a path, `@x` is that path and nothing is read, so the node
  need not exist:
  - the place of `<-`;
  - `with-lock`'s `KEY`, or an element of a `(list ...)` `KEY`
    ([STATE_EXEC_LOCKS.md](STATE_EXEC_LOCKS.md) 4.1);
  - an argument a built-in takes as a state path: the first argument of every `state-*` and
    `msg-*` function (`state-root-path` and `state-unwatch` take none), `lock-query`'s prefix, a
    job's inputs and its `-start` target, `data-save`'s path, and the data argument of the
    `mol.*`, `point-classes.*`, `grid-contours.*` and `contours.info` functions that take a path.
    `(state-get @cfg)` is `(state-get "cfg")`, and `(msg-send @jobs.inbox x)` sends to
    `jobs.inbox`;
  - an argument of a function of the program's whose parameter is written `@name`, in a call
    that names the function: after `(defun relay (@in @out f) ...)`, `(relay @p.in @p.up f)`
    binds `in` to `"p.in"` (2026-12-31).

  Written anywhere else, `@x` reads the node. Inside another expression,
  `(state-get (or @cfg "ui.default"))` reads `cfg` and gets the node its value names. A segment, `(ref "t" @i)`, reads `i`. A function's
  plain parameter gets the value, so after `(defun g (p) (state-get p))`, `(g @cfg)` reads `cfg`
  first.
- **Path parameters.** In a `lambda` or `defun` parameter list, `@name` reads as
  `(ref "name")` like any `@x`, and the form takes it as a parameter `name` that takes a state
  path. The reader has no rule of its own for it, so the printer, `ari fmt` and
  `cvc exec --print` write it back as `@name`, in both dialects. `name` must be one token that
  reads as a symbol: `@a.b`, `@42` and `@"a b"` are errors when the form runs. A string argument
  there is the path, and any other value is a `TypeError` naming the parameter. The string must
  be a path the tree reads as itself: `""`, an empty segment (`"a..b"`, `"cache."`) or a
  space-padded one is a `ValueError` naming the parameter. In the body the path is `name` and
  its node `@{name}`; `@name` there is the node "name", which the loader and `cvc exec` warn
  about ([ARIADNE_SPEC.md](ARIADNE_SPEC.md) 11.2).
  A host marks its own natives' path arguments (`builtins::mark_path_args`,
  [STATE_EXEC_DEVELOPER_GUIDE.md](STATE_EXEC_DEVELOPER_GUIDE.md)). Until 2026-12-27 a built-in got
  the node's value here too; no script in the repository passed `@x` to one.
- A host whose reader predates `@` reads `@x` as the symbol `@x`. Nothing binds it, so the
  script fails when it runs instead of reading another path.
- Quasiquote is not in the grammar (`` ` `` and `,` are reserved). If it comes, its
  unquote-splicing is the one token `,@`, as in Scheme. Then `,@x` splices, and `, @x` unquotes a
  state read.

- A `[` right after a path indexes the node's value: `@t.rows[0]` is `(at (ref "t.rows") 0)`
  ([Indexing](#indexing-and-groups)).

**In YAML.** YAML reserves `@` at the start of a plain value, so an `.ari` field written
`visible_when: @ui.flag` stops the YAML parser before the DSL sees it. Quote the value
(`visible_when: '@ui.flag'`), use a block scalar, or write `(ref "ui.flag")`. Inside a longer
expression it needs nothing: `visible_when: (= @ui.mode "edit")` loads as it is. The `.ari`
loader's error says so.

**In Markdown.** Outside a code span, GitHub reads `@name` as a mention. Keep `@path` examples in
code spans in docs, pull requests and comments.

## Indexing and groups

Joe asked for these on 2026-12-20, for both dialects; the clew reader reads its items with this
parser, so they work in clew too, inside parentheses or not.

| Text | Reads as |
|---|---|
| `row[0]` | `(at row 0)` |
| `cfg["w"]` | `(at cfg "w")` |
| `raster[x, y]` | `(at raster x y)`, which is `raster[x][y]` |
| `m[i][j]` | `(at (at m i) j)` |
| `row[+ i 1]`, `row[(+ i 1)]` | `(at row (+ i 1))` |
| `{f x}` | `(f x)` |
| `{x}` | `x` |
| `~x`, `~(f a)` | `(~ x)`, `(~ (f a))` |

- **`[ ]` indexes the datum right before it**, with no space between: `row [0]` is an error, as is
  a `[` that follows nothing. It takes the whole datum, its `'` or `@` prefix included, so `'x[0]`
  is `(at (quote x) 0)` and `@t.rows[0]` is `(at (ref "t.rows") 0)`. A `~` is looser:
  `~x[0]` is `(~ (at x 0))`, as in C.
- **Parts.** Inside `[ ]`, `,` separates the parts, and each part, like the inside of `{ }`, is
  read as a clew line is: one datum is that datum, several are a call, and operators among them
  read infix ([Infix](#infix)). So `row[+ i 1]` and `row[i + 1]` are both `(at row (+ i 1))`,
  and `(f)` is needed for a call of no arguments. A part may span lines:
  newlines inside `[ ]` and `{ }` are spaces, as inside parentheses. An empty part is an error.
- **`at`** picks by the container at run time, since the reader can't tell a list from a dict: a
  list's element at an int index, as `nth` reads it, or a dict's entry at a string key, as
  `get-attr` reads it. `(at x i j)` takes `j` in what `i` gave. `(<- (at x i ... k) v)` writes
  the last one: `(set-at x i ... k v)`, which is `set-nth` on a list and `set-attr` on a dict.
- **`~x`** is `(~ x)`: C's bit-not. `~` touching a datum's first character makes it; a lone `~`
  is the symbol `~`, the function. `a~b` is still one symbol.
- `,` outside `[ ]`, and `]` or `}` with no `[` or `{` open, are errors. So is a `)` inside
  `[ ]` or `{ }` before they close.
- **Comments.** A comment inside `[ ]` or `{ }` reads as usual, but a conversion that keeps
  comments (`convert_source`, `ari fmt`) refuses it: the printer writes these on one line.
- **Template placeholders.** An `.ari` template fills in its placeholders in the text before the
  text is read, so `(shell-open {i})` runs as `(shell-open 3)`, and a `{i}` left unfilled is the
  group, `i`. A converter (`convert_source`, `clew_to_sexp`, `ari fmt`) reads a `{name}` that
  stands alone as a placeholder (`parse_options::placeholders`) and writes it back as `{name}`, so
  converting a template keeps it. A name is a letter or `_`, then letters, digits, `_`, `-` or
  `.`; a group with more in it (`{a + b}`, `{g x}`), or one with a token right after it, is a
  group.
- **The C operators.** `<<`, `>>`, `&`, `|`, `^` and `~` are names for `shift-left`,
  `shift-right`, `bit-and`, `bit-or`, `bit-xor` and `bit-not`; `==` for `=`; `&&` and `||` for the
  special forms `and` and `or`. In parentheses they are prefix calls, as any call is:
  `(<< x 4)`, `(&& a b)`. Outside them, on a clew line or in a part, they are infix.

## Increment and decrement

Joe chose these on 2026-12-25, with C's values: `++x` adds 1 to `x` and gives the new value,
`x++` adds 1 and gives the old one, and `--x` and `x--` subtract. The reader takes them in both
dialects, inside parentheses or not, as it takes `[ ]` and `@`.

| Text | Reads as | Gives |
|---|---|---|
| `++x`, `--x` | `(++ x)`, `(-- x)` | the new value |
| `x++`, `x--` | `(post++ x)`, `(post-- x)` | the old value |
| `row[i]++`, `++row[i]` | `(post++ (at row i))`, `(++ (at row i))` | |
| `@hits++`, `++@hits` | `(post++ (ref "hits"))`, `(++ (ref "hits"))` | |
| `@t.{i}.n--` | `(post-- (ref "t" i "n"))` | |
| `(nth xs 0)++` | `(post++ (nth xs 0))` | |

- **Joined.** A `++` or `--` at a datum's start is a prefix when it touches a name's first
  character (a letter, `_`, `*` or a non-ASCII byte), an `@` or a `(`. Before anything else
  (`+++`, `--5`, a space) it stays part of a token, as before. After a datum it is a postfix when
  no token character follows it: a name with `++` at its end (`x++`) reads as the name and then
  the `++`, a path's last text (`@a.b++`) as the path and then the `++`, and a `]`, `)`, `"` or a
  path's `}` takes one too. The text before a postfix must not end in `+`, `-` or `.`, so
  `x+++` and `a.++` stay tokens.
- **Binding.** A postfix binds tighter than a prefix, and an index tighter than both, as in C:
  `++row[i]` steps the element, `~x++` is `(~ (post++ x))`, and on a clew line `- x++` is
  `(- (post++ x))`. A `'` or `@` takes the datum after it first, so `'x++` is `(post++ 'x)`, as
  `'x[0]` is `(at 'x 0)`.
- **What steps.** The place is one `<-` writes: a name, an `@path`, `x[i ...]`, `(nth xs i)` or
  `(get-attr d k)`. A name must be bound already, and changes where it is bound, so a function's
  `n++` changes a global `n`. A state node is one atomic update: `(state-incr path 1)` for `++x`,
  `(state-fetch-incr path 1)` for `x++`; a node never written counts as 0, and an int node stays
  an int. An element is `(incr-at x i ... 1)` or `(fetch-incr-at x i ... 1)`. An int stays an int
  (past the int range is an `ArithmeticError`), a float steps by 1.0, and anything else is a
  `TypeError`.
- **Order.** Arguments run left to right, so `i++ + i++` is defined: with `i` at 1 it is 3, and
  `i` ends at 3.
- **Names.** `++`, `--`, `post++` and `post--` alone are the forms' names, so `(++ x)` and
  `(post-- x)` read as before. A variable called `post` steps as `(post++ post)`. A symbol that
  would read as a step, such as `x++`, has no text that reads back as it, and a path whose text
  ends in `++` is written `@"c++"`.
- **Printing.** The printer writes a step joined to its place where that reads back as the
  step, and in parentheses elsewhere: `(++ 'x[0])`, `(post++ post)`.

## Infix

Joe asked for this on 2026-12-20: C's operators infix, with Rust's precedence, and the prefix call
in parentheses kept "as a fallback and to keep consistency with the sexp dialect". It applies to a
clew line's items and to the items of a `[ ]` or `{ }` part, so in both dialects inside brackets
and braces, and never inside parentheses. `infix.h` reads it for the clew reader and the parser.

| Operators, tightest first | Call |
|---|---|
| `-x`, `~x` before a value (unary) | `(- x)`, `(~ x)` |
| `*` `/` `%` | `(* a b)` … |
| `+` `-` | |
| `<<` `>>` | |
| `&` | |
| `^` | |
| `\|` | |
| `..` | `(.. a b c)`: a chain is one call |
| `<` `<=` `>` `>=` `==` `!=` | comparisons don't chain |
| `&&` | the special form `and` |
| `\|\|` | the special form `or` |

Every binary operator is left-associative: `a - b - c` is `(- (- a b) c)`. `..` (Joe, 2026-12-25)
makes one call of a chain instead, `a .. b .. c` being `(.. a b c)`, since joining is associative;
a `{ }` group keeps its own call. `&`, `^` and `|` bind
tighter than the comparisons, as in Rust and Python and unlike C, so `n & 1 == 1` is
`(== (& n 1) 1)`. An operator call is the same call its prefix form makes, so `a == b` is
`(== a b)`, which is `=`, and `a && b` is `(&& a b)`, which stops early as `and` does.

**Where it applies.** An operator is a symbol among the items named above, standing alone: an item
that is the symbol `+`, not one inside a list or the `{+}` that reads as it. In a clew line, or a
`<-` line's `R` (rule 5), or a part:

| Items | Read as |
|---|---|
| no operator after the first | as before: one item, or a call (rule 3) |
| the second a binary operator: `a + b * c` | one infix expression: `(+ a (* b c))` |
| an operator further on: `print x + 1`, `if n & 1 == 1` | the first item, then the rest as one expression, its only argument: `(print (+ x 1))` |
| `=` second: `x = 1` | an error: `<-` assigns, `==` compares |

- So a line that starts with an operator is a prefix call, as before: `+ n 1` is `(+ n 1)`, and
  `- x * 2` is `(- (* x 2))`.
- After a head, an infix expression is the only argument. `f a b + c` is an error; group the
  argument, `f a {b + c}`, or write the call in parentheses.
- An operator passed as a value needs its call in parentheses, which read as before:
  `(reduce + 0 xs)`. As a line, `reduce + 0 xs` reads `reduce + 0` and stops at `xs`.
- `-` before a value is unary: `a * - b` is `(* a (- b))`. Right after a head it is binary, by the
  second-item rule: `print - x` is `(- print x)`; write `print (- x)` or `print {- x}`. `-1` is a
  number and `-x` a symbol, so `x -1` is the call `(x -1)`; `x - 1` subtracts.
- An infix line has no block. To write one over several lines, put it in `{ }`, where newlines are
  spaces.
- A chain is nested left to right, never past `max_depth` levels.

**Errors.** Each is a `parse_error`. On a clew line it is at the item named; in a part, where the
part ends.

| Message | Example |
|---|---|
| `` `*` needs a value before it `` | `a + * b` |
| `` `+` needs a value after it `` | `x <- a +` |
| `two values with no operator between them: …` | `f a b + c`, `reduce + 0 xs` |
| `` `~` goes before the value it inverts: a & ~b `` | `a + b ~ c` |
| `comparisons don't chain: write a < b && b < c` | `a < b < c` |
| `` `=` doesn't assign or compare here: … `` | `x = 1` |
| `a line that is an infix expression has no block: …` | `a + b` with lines under it |

## Clew

Clew writes the data above in logical lines and indented blocks. A clew text reads into the same
values as the classic text it stands for, so a program runs, steps, snapshots and reports coverage
the same either way.

`clew_reader` (`parser.h`) reads it. Set `parse_options::dialect` to `text_dialect::clew` to have
`parse()`, `parse_all()` and `script_reader` use it, and `execute_options::dialect` to have a
scheduler read a script as clew. Nothing selects clew by default, and nothing guesses it from the
text. The hosts select it explicitly: a `.clew` file in `cvc exec` and `cvc coverage report`,
`--dialect clew`, `(parse text "clew")`, pycvc's `Exec.run(src, dialect="clew")`, and in an `.ari`
document `dsl: clew` or a `!clew` tag ([CLEW.md](CLEW.md#which-text-is-clew)). The `.ari` loader
reads a clew field as the s-expressions it reads into (`clew_to_sexp`, `printer.h`), and
coverage maps their lists back to its lines (`source_origin::remap`).

**Items.** A clew text is a sequence of items separated by `atmosphere`. Each item is one
`datum` of the grammar above, and the classic reader reads it. Inside an item the classic rules
apply unchanged, so newlines and indentation inside parentheses, strings and quotes mean nothing.

**Logical lines.**
- An item starts a logical line when the item before it ended on an earlier physical line.
- Otherwise it continues that item's logical line. So the items after a multi-line datum's last
  `)`, on the same physical line, belong to the line the datum started.
- A line's column is its first item's column. Columns are 1-based and counted in bytes, as
  `parse_error` counts them.
- Blank lines and comment lines start nothing.

**Blocks.**
- A line's block is the lines after it that start right of its column, up to the next line that
  starts at or left of it.
- The block's lines all start at one column, the column of its first line. Each line of the block
  is one element of the line's value.

**The top level.** Top-level lines may start at any column. A line at or left of the current
top-level line's column starts the next top-level form, and a line right of it is in its block.

**A line's value:**

| Line | Value |
|---|---|
| `\` and nothing else | a list of its block's values, with no head; `()` with no block |
| operators among the items (rule 7) | first, the items read as [Infix](#infix) says; then the rows below, with one item where the expression stood |
| second item `<-` or `<<-`: `a <- r…` | `(<- a R)` or `(<<- a R)`. `R` is the rest of the line and its block, read as a line of its own: one item and no block is that item, no item and one block line is that line's value, and anything else is a list of the items and then the block's values |
| one item, no block | the item |
| anything else | a list of its items, then one element per line of its block |

`<-`, `<<-` and `\` have this meaning only as items of a line. Inside parentheses they are
ordinary symbols, so `(x <- y)` is a three-element list.

**Errors.** Each is a `parse_error` with the line and column shown.

| Message | When | Position |
|---|---|---|
| `tab in indentation` | a tab before a line's first item | the tab |
| `dedent to column N matches no open block` | a line left of the block it would join, but right of that block's parent line | the line's first item |
| `unexpected ')' outside parentheses` | a `)` where an item would start | the `)` |
| `` `\` (a group) must be alone on its line `` | `\` with other items on its line | the `\` |
| `<- with no value`, `<<- with no value` | `a <-` with nothing after it and no block | the `<-` |
| `lines nested deeper than N levels (state_exec setting parser.max_depth)` | blocks nested past `max_depth` | the line's first item |
| the infix errors ([Infix](#infix)) | an operator with no value on a side, two values with none between, a chained comparison, `=` after the head, a block under an infix line | the item named; for a block, the line's first item |

An item's own errors are the classic ones, at the same positions. `max_depth` bounds how deeply
lines nest, and separately how deeply each item's lists and quotes nest.

**Positions.** With `parse_options::coverage` set, each list gets a start, as classic lists do:
- a list made from a line starts at the line's first item;
- a `<-` line's `R`, when it is a list, starts at its first item after the `<-`, or at the line
  when `R` is only its block;
- a `\` group starts at the `\`;
- a call an infix operator makes starts at its first operand, or a unary one at its operator, on
  a line or in a part;
- a parenthesized list starts at its `(`, as in classic text.

**Reading in slices.** Like `parser`, `clew_reader` is stackless: its open lines are a heap stack.
It is also resumable: `read(out, budget)` counts only the items' tokens. A top-level form is
complete when the next line at or left of its column starts, or when the text ends. So a scheduler
reads a clew script in slices with `parser.step_tokens`, as it reads classic text. A process
snapshotted while reading keeps the script's dialect (`reading.dialect` in the snapshot).

**Classic text read as clew.** Clew is almost a superset of the classic text:
- a script with one top-level form per line, whose continuation lines are inside its parentheses,
  reads the same;
- several top-level forms on one line read as one list of them;
- a form followed by a more deeply indented one reads as a list of both.

`state_exec_corpus_test` reads every corpus script both ways and pins the few that differ. Clew
stays opt-in because of them.

[CLEW_GRAMMAR.md](CLEW_GRAMMAR.md) works through these rules' fine points, with examples that
`state_exec_corpus_test` reads.

## Changes from the pre-grammar parser

Phase P1b adds the nesting limit and the parser settings to the hand-written parser. Phase S1
(the clew sugar, Joe, 2026-12-20) adds indexing, groups, `~x`, `{ }` path segments and the
`0x`/`0o`/`0b` integers to it, ahead of P2, and S2 the infix operators in parts. Phase P2 replaces the hand-written lexer with the
grammar, including the rest of the number syntax. P3 adds
the Unicode source rules and strict escapes. P4 adds octal escapes, the extra C escapes and raw
strings. Every row is a case in `state_exec_grammar_test`.

| Input | Pre-grammar parser | Grammar | Phase |
|---|---|---|---|
| `a)` (a stray `)`) | the symbols `a` and `)` | error | P2 |
| `` `a ``, `a\b` | odd one-character or glued symbols | error (reserved) | P2 |
| `[a]`, `a,b`, `{}` | odd one-character or glued symbols | error (a `[` with nothing before it, `,` outside `[ ]`, an empty group) | S1 |
| `a[0]`, `{f x}`, `@a.{i}` | glued symbols | `(at a 0)`, `(f x)`, `(ref "a" i)` | S1 |
| `a\|b`, `~x` | `a` and `\|b`; the symbol `~x` | the symbol `a\|b`; `(~ x)` | S1 |
| `{a + b * c}`, `row[i + 1]` | glued symbols | `(+ a (* b c))`, `(at row (+ i 1))` | S2 |
| `parse("1 2")` | `1`; the rest is ignored | error | P2 |
| `'` at end of input | `(quote nil)` | error | P2 |
| 100001 nested lists | parsed (no limit) | error at the default `max_depth` | P1b |
| `; c` CR `1` | comment runs to LF, so no datum | `1` | P2 |
| `0x1F` | `31.0`, a double (via `strtod`) | `31` | S1 |
| `0o17`, `0b101` | symbols | integers | S1 |
| `0xFFFFFFFFFFFFFFFF` | a double | `-1`, a 64-bit pattern | S1 |
| `#x1F`, `1_000` | symbols | integers | P2 |
| `0xZZ`, `0x` | symbols | error | S1 |
| `#bar` | a symbol | error | P2 |
| `007` | `7` | error | S1 |
| `+5` | `5.0`, a double | `5` | P2 |
| `9223372036854775808` | `9.2233720368547758e18`, a double | error | P2 |
| `inf`, `nan`, `-INF` | doubles | symbols | P2 |
| `+inf.0`, `-inf.0`, `+nan.0` | symbols | doubles | P2 |
| `1e999` | `+inf` | error | P2 |
| `1.5` with a `,`-decimal C locale set by the host | symbol (from reading `strtod`; not tested) | `1.5` | P2 |
| bytes that are not UTF-8 | kept in the symbol or string | error | P3 |
| U+FEFF at the start | a symbol before the first datum | skipped | P3 |
| NBSP between `a` and `b` | one symbol, `a b` with an NBSP | error | P3 |
| NEL or U+2028 between `a` and `b` | one symbol | two symbols | P3 |
| a raw bidi control or C0 control, in a string or comment | kept | error | P3 |
| `"\q"` | `\q`, backslash kept | error | P3 |
| `"\uD800"`, `"\u{110000}"` | U+FFFD | error | P3 |
| error columns | bytes | code points | P3 |
| `"\101"`, `"\012"` | `\101`; NUL then `12` | `A`; LF | P4 |
| `b"\377"`, `b"\400"` | `\377` kept; `\400` kept | the byte FF; error | P4 |
| `"\a\b\f\v"` | backslashes kept | BEL BS FF VT | P4 |
| `r"a\nb"`, `br"…"` | the symbol `r` or `br`, then a string | raw string, raw bytes | P4 |
| `r#"say "hi""#` | a symbol `r#`, strings and symbols | raw string `say "hi"` | P4 |

## Printing

`to_string` (`types.h`) shows a value, for display. It writes a float in its shortest round-trip
form (`std::to_chars`): `0.30000000000000004`, `1e+21`, a whole float as an integer's digits
(`2`), and the specials as `inf`, `-inf` and `nan`. It writes a string's text in quotes with no
escapes, and stops at 64 KiB.

The printer (`printer.h`) writes code as text that the reader reads back as the same values, as
s-expressions or as clew. `print_source(form, opts)` writes one form, `print_script(forms, opts)`
a script with each form starting a line, and `to_clew(form, width)` one form as clew. A program
calls it as `(unparse code [dialect [width]])`. `convert_source(text, from, opts)` converts a
whole text and keeps its comments and each literal's spelling (`0xFF` stays `0xFF`, not the `255`
the table below writes), and `cvc exec --print sexp|clew -f FILE` runs it on a script
([CLEW.md](CLEW.md#converting-a-file) says where each comment goes).

| Value | Written |
|---|---|
| nil | `nil` |
| true, false | `#t`, `#f` |
| an int | its digits |
| a float | its shortest round-trip text, with `.0` added when that is only digits: `2.0`, `-0.0`, `1e+21`, `inf`, `nan` |
| a string | in quotes, with `\"`, `\\`, `\n`, `\t`, `\r`, `\0`, and `\xNN` for any other byte below 0x20 and for 0x7F. Other bytes are written as they are. |
| bytes | `b"…"`, with `\"`, `\\` and `\xNN` for each byte that isn't printable ASCII |
| a symbol | its name |
| `(quote x)` | `'x` |
| `(ref "p")` | `@p` when `p` is one token that doesn't start with `@`, else `@"p"` |
| `(ref x)`, `x` a list of one or more | `@` and `x`: `@(f x)`, `@'x`, `@@p` |
| `(ref seg ...)`, any other | an @path with `{ }` segments: `@t.row.{i}`, `@{p}`; a string segment is written as text when it is a token with no `.` at either end and doesn't follow another |
| `(at x i ...)`, two or more after `at` | `x[i, ...]` |
| `(~ x)` | `~x` |
| `(op a b)`, `op` a binary operator, in clew | `a op b` where rule 7 reads it back: a whole line, a `<-` value, a head's only argument, an index or a path's segment; `{a op b}` among several arguments or where precedence needs it; prefix inside parentheses and in s-expressions |

- Where a prefix would split them, these keep their parentheses: `(quote (at x 0))` is
  `'(at x 0)`, not `'x[0]`, and `(ref (~ x))` is `@(~ x)`. An `x` written `~y` inside `x[...]`
  keeps its parentheses too: `(~ y)[0]`.
- A hex, octal or binary integer is written in decimal, so a conversion turns `0xFF` into `255`.

- With `print_options::strict`, the default, a value that wouldn't read back is an error
  (`std::invalid_argument`):
  - a closure, dict, native function, generator or data object;
  - a symbol whose name reads as something else: `12`, `nil`, `a b`, a name that starts with `@`;
  - a list that contains itself.

  Without it, such a value is written as `to_string` shows it.
- `print_options::max_bytes` stops a text that would pass it (`std::length_error`). A list shared
  many times over can be far longer written out than it is in memory. `unparse` stops at 1 MiB.
- The layout is the same in both spellings. A list goes on one line when it fits in
  `print_options::width` (96), and otherwise keeps its head and header arguments on the line, with
  each other argument on a line of its own. Clew writes a list as a line without its parentheses,
  writes `(<- t v)` infix, and writes a body form whose body holds a call as a block.
  [CLEW.md](CLEW.md#converting-a-file) has the rules, with an example.
- Comments aren't values, so printed text has none.

What the printer writes reads back as what it printed:
- `state_exec_corpus_test` writes every corpus script both ways, at widths 96, 40 and 0, and reads
  each back. It also writes each `lisp` block in the docs that is paired with a `clew` block as
  clew and reads that back.
- `ariadne_doc_coverage_test` does the same for every DSL text of the repository's documents.

Infinity and NaN are written `inf`, `-inf` and `nan`, which today's reader reads as floats. P2 makes
those symbols and reads `+inf.0`, `-inf.0` and `+nan.0` as the floats. The printer changes with
it, and these tests show where it must.

## Not in the grammar

`with-lock` (docs/STATE_EXEC_LOCKS.md) needs nothing here: it is recognized by the value its name
is bound to, not by the grammar, and its options (`:shared`, `:timeout`, `:as`, ...) are plain
symbols that start with `:`.

These were considered and left out. Each would need its own decision:

- block comments (`#| … |#`) and datum comments (`#;`);
- quasiquote, unquote and unquote-splicing (the reserved `` ` `` and `,`; unquote-splicing would
  be the one token `,@`, see [State references](#state-references));
- quoted symbols, dict literals and vector literals: `|…|`, `{…}` and `[…]` were kept for them
  until 2026-12-20, when Joe gave `[ ]`, `{ }` and `|` to indexing, groups and C's `|`, so each
  would need another spelling;
- hex byte literals such as `#x"de ad be ef"`;
- `\N{NAME}` escapes, which need the Unicode name tables;
- line continuations inside strings;
- hex floats;
- NFC normalization of symbols or strings.

## Tests and corpus

- `src/cvc/tests/state_exec_grammar_test.cpp` checks the grammar itself:
  - every EBNF production above is defined once, and every one except `program` and
    `single_datum` is used;
  - every production has at least one accept or reject case;
  - each case holds once its phase has landed, and still differs while its phase is pending.
    `kLanded` in the test lists the phases that have landed.
- `src/cvc/tests/state_exec_corpus_test.cpp` parses the corpus: every DSL script the repo carries,
  drawn from the `.ari` files, the docs' `lisp` blocks, the C++ test sources and the pycvc tests.
  It compares each parse with `state_exec_corpus/expected.txt`, so a parser change cannot alter
  how an existing script reads without that file changing in the same PR.
  - It also reads each corpus script as clew and pins the scripts that read differently.
  - It checks that every `clew` block in the docs reads as the same forms as the `lisp` block
    before it.
- `src/cvc/tests/state_exec_parser_test.cpp` has the clew reader's cases (`ClewReader.*`): each
  rule, each error and its position, the top level, and reading in slices. It has the state
  references' cases too (`StateRef.*`), and `state_exec_coverage_test` checks where their lists
  start.

To regenerate the corpus after adding scripts, run the extractor (it needs PyYAML), then rewrite
the expected parses:

```sh
python src/cvc/tests/gen_state_exec_corpus.py
CVC_UPDATE_GOLDENS=1 build/bin/state_exec_corpus_test
```

The corpus held 597 scripts when it was made, and all of them parse under the pre-grammar
parser. Of the grammar's intentional changes, only the reserved `{` `}` touch any of them: a dict
literal sketched in roadmap/STATE_BINARY_STREAMING.md, which no parser has implemented. The 177
s-expression scripts in txwtf's cfos tests, checked for the txwtf.cfos-to-state_exec port, touch
none.

The expected parses use the test's own dump format (`state_exec_grammar_dump.h`), not
`to_string`. In that format:
- integers print in decimal;
- whole doubles print as `N.0`, other doubles in the shortest form that reads back exactly, and
  the specials as `+inf.0`, `-inf.0` and `+nan.0`;
- strings print escaped, bytes as `b"…"`, and nil as `nil`;
- a symbol is wrapped in `|…|` when its bare text would read as something else;
- a parse error prints as `!error line:col`.

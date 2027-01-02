# Clew grammar: the fine points

Clew's rules are short. [CLEW.md](CLEW.md#the-seven-rules) gives the seven, and
[STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#clew) states them exactly, with the error table,
positions and reading in slices. This page covers what follows from the rules at the edges:
which line an item belongs to, when a block closes, what an assignment's value is, and what can't
be written as a line. It also says why each rule is the way it is.

Every `clew` block on this page is read by `state_exec_corpus_test`
(`EveryClewBlockInTheDocsReadsAsItsLispBlock`). Each must read without error, and each one right
after a `lisp` block must read as the same forms. A block marked `clew printed` must also be
exactly what the printer writes for its `lisp` block. So these examples can't drift from the
reader. Text that is an error is shown in tables instead.

- [How the reader decides](#how-the-reader-decides)
- [Which line an item belongs to](#which-line-an-item-belongs-to)
- [Columns and indentation](#columns-and-indentation)
- [Blocks and the top level](#blocks-and-the-top-level)
- [A line of one item](#a-line-of-one-item)
- [Assignment](#assignment)
- [Groups](#groups)
- [Brackets, braces and `~`](#brackets-braces-and-)
- [Operators](#operators)
- [What the printer keeps in parentheses](#what-the-printer-keeps-in-parentheses)
- [Classic text read as clew](#classic-text-read-as-clew)
- [Errors, by example](#errors-by-example)

## How the reader decides

`clew_reader` (`parser.h`, `clew_reader.cpp`) reads each item with the classic reader. Around the
items it keeps a stack of open lines, innermost last, and does this for each item:

1. It skips whitespace and comments. A `)` where an item would start is an error.
2. If the item before it ended on an earlier physical line, or there is none, the item starts a
   logical line:
   - a tab between the start of its physical line and the item is an error;
   - every open line whose column is at or right of the item's column is complete, innermost
     first. Each one's value goes into the block of the line under it, or is a top-level form
     when no line is left open;
   - if a line is still open, the new line joins its block. The first line to join sets the
     block's column, and a later line at any other column is an error;
   - the new line opens.
3. The item joins the innermost open line.

At the end of the text every open line completes. So a top-level form is complete as soon as a
line at or left of its column starts: the reader never looks further ahead than that, and it can
return each form before it has read the rest of the text.

Each complete line's value comes from [the table](STATE_EXEC_GRAMMAR.md#clew): a `\` group, an
assignment, a lone item, or a list of the items followed by the block's values.

## Which line an item belongs to

An item continues the logical line of the item before it when that item ended on the same
physical line. This is what lets a parenthesized datum run over several lines and the line go on
after it:

- In `foo (bar` / `baz) qux`, `baz)` is inside the parentheses, so its column means nothing.
  `qux` follows the `)` on that physical line, so it continues `foo`'s line.
- `child` is the first item on its physical line, so it starts a line. Its column is right of
  `foo`'s, so it is in `foo`'s block.
- A string that runs over lines is one item as well, and its newlines are part of the string.
- Comment lines and blank lines start nothing. Their column means nothing to the reader, so they
  never close a block. Only a converter looks at a comment's column, to decide where to keep it
  ([CLEW.md](CLEW.md#converting-a-file)).

```lisp
(foo (bar baz) qux child)
(print "two
lines" 3)
(f a b)
```

```clew
foo (bar
  baz) qux
  child
print "two
lines" 3
f a
; a comment at column 1 doesn't close f's block
  b
```

## Columns and indentation

- **Only a line's first item has a column that matters.** The other items' columns, and anything
  inside parentheses, don't count.
- **How deep to indent is up to each block.** One space deeper than the line above is enough,
  and blocks don't have to share a width. All the lines of one block must start at the column
  its first line set.

  ```lisp
  (defun f (x) (if x (g x) 0))
  ```

  ```clew
  defun f (x)
   if x
        g x
        0
  ```

- **A tab in indentation is an error,** because the line's column would then depend on the tab
  width. A tab anywhere else, between items or inside parentheses, is whitespace: `a\tb` followed
  by `  (c` and `\td)` reads as `(a b (c d))`.
- **Columns count bytes** from the last newline today, as `parse_error` reports them. P3 changes
  `parse_error` to count code points ([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#source-text)).
  Indentation is spaces, which are one byte each, so a line's column is the same either way.
- **Lines end at LF.** CR is whitespace, so a file with CRLF line ends reads the same as one with
  LF ends.

## Blocks and the top level

- **A line deeper than the line before it opens that line's block.** That is never an error. Only
  a line that dedents to a column no open block uses is an error, such as column 3 when the
  block's column is 5 and its parent's is 1 ([errors](#errors-by-example)).
- **A dedent closes every line at or right of the new line's column.** Here `c` closes `b`'s
  line, `d` joins `a`'s block beside `b`, and `e` closes `a`:

  ```lisp
  (a (b c) d)
  e
  ```

  ```clew
  a
    b
      c
    d
  e
  ```

- **Top-level lines may start at any column,** the first one included, so a script pasted with
  its indentation reads the same. A line at or left of the current top-level line's column starts
  the next top-level form. A line right of it is in that form's block, even when the script meant
  it as a new form.

  ```lisp
  (a b)
  (c d)
  ```

  ```clew
      a
        b
    c
      d
  ```

## A line of one item

A line with one item and no block is that item, not a list of it. This is so that a block's line
can be a plain value: an `if`'s branches `10` and `n` below are values, not calls of `10` and `n`.
It has consequences:

- A call with no arguments keeps its parentheses, `(now)` and `(f)`, and a bare `f` on a line is
  the symbol.
- A line with one item and a block is a list, so `begin` with lines under it is a call of `begin`.

```lisp
(if (> n 10) 10 n)
(print (now))
(f)
(begin a b)
```

```clew
if (> n 10)
  10
  n
print (now)
(f)
begin
  a
  b
```

## Assignment

**Only the second item makes a line an assignment.** `a <- r…` is `(<- a R)`, and `<<-` is read
the same way. A line's first item is always its target or its head, so assignment has no
precedence to learn, and a list headed by `<-` can still be written as a line. So:

- `<- x 5`, with the arrow first, is the list `(<- x 5)`, as a prefix call;
- `a b <- c` is the list `(a b <- c)`;
- `x '<- 5` is `(x (quote <-) 5)`: `'<-` is a quoted symbol, not the symbol `<-`.

```lisp
(<- x 5)
(a b <- c)
(x (quote <-) 5)
```

```clew
<- x 5
a b <- c
x '<- 5
```

**`R` is the rest of the line and its block, read as a line of its own:**

- One item and no block is that item: `x <- 5`, `xs <- '(1 2 3)`.
- No item and one block line is that line's value.
- Anything else is a list: the items after the arrow, then the block's values. A block under an
  assignment with items adds to them, so `x <- f a` with `b` under it is `(<- x (f a b))`.
- `x <-` with nothing after it and no block is an error.

`R` is a list of what follows, not a quoted list, so it is evaluated:

- `xs <- 1 2 3` is `(<- xs (1 2 3))`, which calls `1`. Write `xs <- list 1 2 3` or
  `xs <- '(1 2 3)`.
- `z <-` with two lines under it is a list of the two lines' values, `((f a) (g b))`, so the first
  line's result is called with the second's. To compute a value in several steps, use `begin`:
  `y <- begin`, with the steps under it.

```lisp
(<- x (f a b))
(<- xs (1 2 3))
(<- xs (list 1 2 3))
(<- xs (quote (1 2 3)))
(<- z ((f a) (g b)))
(<- y (begin (print "computing") (* 6 7)))
```

```clew
x <- f a
  b
xs <- 1 2 3
xs <- list 1 2 3
xs <- '(1 2 3)
z <-
  f a
  g b
y <- begin
  print "computing"
  * 6 7
```

**The target is any item:** a symbol, `@path`, an index such as `row[0]`, or a list such as an
element of a list. A string reads as a target too, but it is no place: running `"count" <- 0` is a
`TypeError` that says to write `@count <- 0` (Joe, 2026-12-20). Infix is only for a whole line. An assignment inside a line is a list like any
other and keeps its parentheses, as in `g (<- y 2)`. Inside parentheses `<-` is an ordinary
symbol, so `(x <- y)` is a list of three symbols.

```lisp
(<- (nth row 0) "id")
(<- (at cfg "w") 640)
(<- (ref "ui.page") 2)
(g (<- y 2))
```

```clew
(nth row 0) <- "id"
cfg["w"] <- 640
@ui.page <- 2
g (<- y 2)
```

## Groups

A line holding only `\` is a list of its block's values, with no head. Some forms take a list of
lists, such as `let`'s bindings. Written as lines, the first would become the head of a call, and
`\` is how a list of lines gets no head.

- `\` must be alone on its line. `let \`, `x <- \` and `\ a` are errors. Put the `\` on a line
  of its own under the line it belongs to.
- `\` with no block is `()`.
- A `let` with one binding still needs the group. Without it, `let` with `n 1` and `+ n 1` under
  it reads as `(let (n 1) (+ n 1))`, with a binding where the list of bindings belongs. A short
  binding list can also stay in parentheses on the `let` line, which is how the printer writes it
  when it fits.

```lisp
(let ((w 640) (h 480)) (* w h))
(let ((n 1)) (+ n 1))
```

```clew
let
  \
    w 640
    h 480
  * w h
let
  \
    n 1
  + n 1
```

```lisp
(let ((w 640) (h 480)) (* w h))
```

```clew printed
let ((w 640) (h 480))
  w * h
```

Under an assignment, `\` changes the value only when one line is under it. With one line, `x <-`
gives that line's value and `\` gives a list holding it. With two or more lines, both give a list
of them.

```lisp
(<- one ((1 2)))
(<- flat (1 2))
(<- pairs ((1 2) (3 4)))
(<- pairs ((1 2) (3 4)))
```

```clew
one <-
  \
    1 2
flat <-
  1 2
pairs <-
  \
    1 2
    3 4
pairs <-
  1 2
  3 4
```

## Brackets, braces and `~`

`x[i]`, `{ }`, `@a.{i}` and `~x` (Joe, 2026-12-20) are in the classic reader, so clew reads each
as one item, whatever the line around it ([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#indexing-and-groups)
has the exact rules):

- A bracket or brace that runs over lines is one item, as a parenthesized datum is. The item after
  its `]` or `}` continues the line, and the lines inside it have no columns that matter.
- Inside `[ ]` and `{ }` the text is read as a clew line is, but on one logical line: one item is
  that item and several are a call, so `row[+ i 1]` and `{f x}` call. There are no blocks inside
  them; a newline there is a space.
- `[` takes the item right before it, with no space: `print row [0]` is an error, not
  `(print row (0))`. A line can start with an index: `row[0] <- 1`.
- `~` touching an item makes `(~ item)`. A lone `~` is the symbol, so `~ x` on a line is the call
  `(~ x)` too, by the line rule.
- A line that is only `{f x}` is `(f x)`: one item, a list.

```lisp
(<- (at raster x y) (| (at raster x y) 1))
(<- (ref "t" (+ i 1) "v") 0)
(print (at row (+ i 1)) (f x))
```

```clew
raster[x, y] <- | raster[x, y] 1
@t.{
  + i 1
}.v <- 0
print row[+ i 1] {f x}
```

## Operators

Rule 7 (Joe, 2026-12-20) reads C's operators infix, with Rust's precedence
([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#infix) has the table). The reader decides by where
the operators stand among a line's items, before rules 3 and 5 see them, and after rule 1, so
nothing inside parentheses changes. Each part of `[ ]` and `{ }` is read the same way.

- **The second item decides.** If it is a binary operator, the whole line is one expression:
  `a + b * c`. If an operator stands further on, the first item is the head and the rest is one
  expression, its only argument: `print x + 1`. With none after the head, the line reads as
  before, so `+ n 1`, whose operator is the head, is still a prefix call.
- **Why the head stays out.** `if n & 1 == 1`, `while i < n` and `return x * 2` are the lines
  this is for. A line can't be both `head arg` and an expression whose first operand is the head,
  so the second item settles it, and that is the one place `-` can mislead: `print - x` is the
  subtraction `(- print x)`.
- **One argument.** `f a b + c` is an error rather than `(f a (+ b c))`. Group it, `f a {b + c}`.
  Several computed arguments are each grouped: `max {a + 1} {b + 1}`.
- **Operators as values.** An operator standing alone after a head is always one, so
  `reduce + 0 xs` reads `reduce + 0` and then fails at `xs`. Inside parentheses it is a plain
  symbol again: `(reduce + 0 xs)`. `{+}` reads as the symbol `+` too, which is an operator on a
  line, so it doesn't help.
- **No chains of comparisons.** `a < b < c` is an error, not `(< (< a b) c)`. Write
  `a < b && b < c`, or the variadic call `(< a b c)`.
- **A chain of `..` is one call.** `a .. b .. c` is `(.. a b c)`, not `(.. (.. a b) c)`: joining
  is associative, and one call joins once. A group or a parenthesized call stays a call of its
  own, so `{a .. b} .. c` is `(.. (.. a b) c)`, and the printer groups a `..` operand of `..` on
  either side.
- **`=` is not an operator.** `x = 1` is an error, since it would otherwise be the call
  `(x = 1)`. `<-` assigns and `==` compares; `= a b` is still the prefix call.
- **Blocks.** An infix line has no block, and neither has a `<-` line whose value is one. A block
  belongs to a head: `if a < b` with lines under it is `(if (< a b) ...)`.
- **Numbers and symbols.** `-1` is a number and `-x` a symbol, so `x -1` is `(x -1)`. `a-b` is a
  symbol too: spaces separate operators, as they separate every item.

```lisp
(print (- x))
(- print x)
(f a (+ b c))
(reduce + 0 xs)
(<- y (- x 1))
(x -1)
(if (< a b) (f a) (g b))
```

```clew
print {- x}
print - x
f a {b + c}
(reduce + 0 xs)
y <- x - 1
x -1
if a < b
  f a
  g b
```

The printer writes `(op a b)` infix where the reader reads it back: a whole line, a `<-` value, a
head's only argument, an index or a path's segment, and in `{ }` among several arguments or where
an operand binds looser than its operator. It keeps a call prefix when an operand is an operator
symbol, `=`, `<-` or `<<-`, and writes a line with one of those after its head in parentheses.

```lisp
(+ (* a b) c)
(* (+ a b) c)
(- (- a b) c)
(- a (- b c))
(== (< a b) c)
(f (+ a b) c)
(+ a b c)
(reduce + 0 xs)
```

```clew printed
a * b + c
{a + b} * c
a - b - c
a - {b - c}
{a < b} == c
f {a + b} c
+ a b c
(reduce + 0 xs)
```

## `++` and `--`

- **Joined or not at all.** `x++` and `++x` are steps only joined to their place. `x ++` is two
  items, a call of `x`, and a line `++ x` is the call `(++ x)`, which is the prefix step after all.
- **A token decides.** The reader looks at a token's own characters: `a+++b` is one symbol,
  `x+++` too (the text before the `++` ends in `+`), and `--5` is a symbol, since a digit doesn't
  start a name. `post++` is the form's name, never a step on `post`.
- **Paths.** `@a.b++` gives up the `++` of its last text, `@t.{i}++` and `@t.{i}.n--` likewise;
  a node named `c++` is `@"c++"`.
- **Values.** They are expressions: `y <- x++ * 2` reads `x`, adds 1 to it, and doubles the old
  value.

## What the printer keeps in parentheses

The printer (`print_source`, `print_script`, `to_clew`) writes a list as a line whenever the line
reads back as the same list. These lists can't be written as lines:

- `()` and a list of one element, such as `(f)` or `(begin)`: a line of one item is that item.
- `(quote x)` and `(ref x)` are written `'x` and `@x`, which are items of their own. `(ref name)`
  with a symbol is written `@{name}`, because `@name` would read the node called "name";
  `(at x i)` is `x[i]` and `(~ x)` is `~x`.
- Where a prefix would take less than the whole list, the list keeps its parentheses:
  `(quote (at x 0))` is `'(at x 0)`, since `'x[0]` reads as `(at 'x 0)`.
- A list whose second element is `<-` or `<<-`, such as `(a <- b c)`: as a line it would read as
  an assignment. A three-element assignment `(<- t v)` is written infix, `t <- v`, when it is a
  whole line, and with its parentheses inside one.

```lisp
(print (now))
(f)
(<- xs (list 1))
(list (quote a) (ref "ui.page") (ref name) (at row 0))
(g (<- y 2))
(a <- b c)
(<- (x) 5)
(begin)
```

```clew printed
print (now)
(f)
xs <- list 1
list 'a @ui.page @{name} row[0]
g (<- y 2)
(a <- b c)
(x) <- 5
(begin)
```

The layout, which decides how many header arguments stay on a line before the block starts, is in
[STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#printing).

## Classic text read as clew

Classic text with one top-level form a line, whose continuation lines are inside its
parentheses, reads the same as clew:

```lisp
(defun f (x)
  (* x 2))
(f 1)
```

```clew
(defun f (x)
  (* x 2))
(f 1)
```

Two shapes read differently. Several forms on one line are one line, a list of them. A form
followed by a more deeply indented one is a line with a block, so it is a list of both:

```lisp
((set a 1) (set b 2))
((f x) (g y))
```

```clew
(set a 1) (set b 2)
(f x)
  (g y)
```

This is why clew is opt-in: nothing reads text as clew unless it is asked to
([CLEW.md](CLEW.md#which-text-is-clew)). `state_exec_corpus_test` reads every corpus script both
ways and pins the few that differ.

## Errors, by example

Each is a `parse_error` at the line and column shown. `state_exec_parser_test`
(`ClewReader.IndentationErrorsSayWhere`, `ClewReader.OtherErrorsSayWhere`, `Sugar.ClewErrorsSayWhere`,
`Infix.ErrorsSayWhere`)
pins these. Texts are
written as C strings, so `\n` is a newline and `\t` a tab.

| Text | Error |
|---|---|
| `a\n\tb` | `2:1 tab in indentation` |
| `a\n  \tb` | `2:3 tab in indentation`, at the tab |
| `a\n    b\n  c` | `3:3 dedent to column 3 matches no open block`. `a`'s block is at column 5 |
| `a\n  b\n    c\n   d` | `4:4 dedent to column 4 matches no open block`. `b`'s block is at column 5, `a`'s at 3 |
| `a )` | `1:3 unexpected ')' outside parentheses` |
| `(a))` | `1:4 unexpected ')' outside parentheses` |
| `a \` | ``1:3 `\` (a group) must be alone on its line`` |
| `x <-` | `1:3 <- with no value`, at the arrow |
| `x <<-` | `1:3 <<- with no value` |
| `print row [0]` | ``1:11 `[` indexes what is right before it, with no space between: row[0]`` |
| `f a,b` | ``1:4 `,` separates the indices in [ ]: raster[x, y]`` |
| `x <- 017` | `1:6 an integer can't start with 0: write 0o17 for octal, or drop the zeros for decimal` |
| `x <- a +` | ``1:8 `+` needs a value after it`` |
| `a + * b` | ``1:5 `*` needs a value before it`` |
| `f a b + c` | `1:5 two values with no operator between them: …`, at `b` |
| `a < b < c` | `1:7 comparisons don't chain: write a < b && b < c`, at the second `<` |
| `a + b ~ c` | ``1:7 `~` goes before the value it inverts: a & ~b`` |
| `x = 1` | ``1:3 `=` doesn't assign or compare here: …`` |
| `a + b\n  c` | `1:1 a line that is an infix expression has no block: …` |
| `row[i +]` | ``1:8 `+` needs a value after it``, where the part ends |

- An item's own errors, such as an unclosed `(` or string, are the classic reader's, at the same
  positions.
- A stray `)` is always an error in clew. Classic text still reads `a)` as two symbols until P2
  ([STATE_EXEC_GRAMMAR.md](STATE_EXEC_GRAMMAR.md#changes-from-the-pre-grammar-parser)).
- Lines nested deeper than `parser.max_depth` are an error as well.

#ifndef CVC_STATE_EXEC_PRINTER_H
#define CVC_STATE_EXEC_PRINTER_H

// The printer: code (values) written as DSL text that the reader reads back as the same values, in
// either spelling, s-expressions or clew (docs/STATE_EXEC_GRAMMAR.md "Printing", docs/CLEW.md).
// to_string (types.h) is for showing a value; this is for writing code.

#include <cstddef>
#include <cvc/state/state_exec/parser.h> // text_dialect
#include <cvc/state/state_exec/types.h>
#include <string>
#include <vector>

namespace cvc::state_exec {

/// How print_source and print_script lay out code.
struct print_options {
  /// The spelling: s-expressions, or clew's lines and blocks.
  text_dialect dialect = text_dialect::sexp;
  /// A list stays on one line when the line fits in this many columns (bytes). One that doesn't
  /// fit breaks: its head and first arguments stay on the line, and each of the rest goes on a
  /// line of its own below, 2 columns deeper. An atom never breaks, so a line that holds a long
  /// one runs past the width. In clew, a body form (`defun`, `lambda`, `let`, `if`, `for`,
  /// `while`, `begin`, `try`, `catch` and a few more) also breaks when its body holds a call.
  std::size_t width = 96;
  /// Refuse, with std::invalid_argument, a value the reader can't read back: a closure, dict,
  /// native function, generator or data object; a symbol whose name reads as something else (a
  /// number, `nil`, a name with a space); a list that contains itself. Off, such a value is
  /// written as to_string shows it, for display.
  bool strict = true;
  /// Stop with std::length_error once the text passes this many bytes. 0: no limit.
  std::size_t max_bytes = 0;
  /// Write a symbol named `{name}`, a template's placeholder that the reader kept
  /// (parse_options::placeholders), as it is, though it reads back as that symbol only with that
  /// option. convert_source and clew_to_sexp set it.
  bool placeholders = false;
};

/// `form` as text that parse() with `opts.dialect` reads back as `form`, with no newline at the
/// end. `(quote x)` is written `'x`, and `(ref "p")` `@p`. A string is written with escapes
/// (`\n`, `\t`, `\r`, `\0`, `\"`, `\\`, `\xNN` for other control bytes), and a float always
/// reads back as a float (`2.0`, not `2`). `#f` reads back as the bool false.
/// Comments aren't values, so a printed script has none.
std::string print_source(const value_t &form, const print_options &opts = {});

/// `forms` as a script: each top-level form starts a line at column 1, and the text ends with a
/// newline (empty for no forms). parse_all() with `opts.dialect` reads it back as `forms`.
std::string print_script(const std::vector<value_t> &forms, const print_options &opts = {});

/// print_source(form) in clew, `width` columns wide.
std::string to_clew(const value_t &form, std::size_t width = 96);

struct text_remap; // coverage.h

/// A clew text (docs/CLEW.md) as the s-expressions it reads into: print_script's text, each form
/// starting a line, with each literal and each template placeholder (`{i}`,
/// parse_options::placeholders) written as it is in `clew` (convert_source). A clew error is the
/// parse_error the reader throws, at its place in `clew`. With `remap`, also where each list of
/// the result starts in it and in `clew` (sorted as source_origin::remap keeps it), and where the
/// result's first form is written, so coverage can key what runs as the result where it is written.
std::string clew_to_sexp(const std::string &clew, std::vector<text_remap> *remap = nullptr);

/// `text`, read as `from`, written as `to.dialect` with its comments kept: a converter for source
/// files, where print_script is for code. Each `;` comment goes back where it was among the
/// forms: on a line of its own before the same form, element or block line, or at the end of the
/// line of the one it followed. A run of blank lines between two lines is kept as one. Layout is
/// the printer's, so a list with a comment inside it is written over several lines. Each literal is
/// written as it was: a number as its digits were (`0xFF`, `0o17`, `1.50`, `1e3`), `#t` or `true`,
/// `#f`, `false` or `nil`, and a string or byte string with its escapes. A template's placeholder
/// that stands alone stays `{name}` (parse_options::placeholders). Only a path's text is the
/// path's: `(ref "a.b")` is written `@a.b`, as print_source writes it. Converting
/// the result back gives the forms and comments again (the round trip is tested in both
/// directions over the corpus and every `.ari` DSL text).
/// The result is checked before it is returned: it must read back, in `to.dialect`, as the same
/// forms with the same comments in the same order, and each literal written as it was.
/// @throws parse_error when `text` doesn't read as `from`.
/// @throws std::invalid_argument for a value print_source refuses (`to.strict` is used).
/// @throws std::runtime_error when the result fails that check, for a comment the layout can't
/// hold: one more than 64 blocks deep, say.
std::string convert_source(const std::string &text, text_dialect from,
                           const print_options &to = {});

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_PRINTER_H

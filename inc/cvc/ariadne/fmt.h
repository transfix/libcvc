// fmt.h — `ari fmt`: a document's programs reformatted, or converted between s-expressions and
// clew, in its own text (docs/CLEW.md, "Converting a file"; state-exec-lang T1-5b).
#ifndef CVC_ARIADNE_FMT_H
#define CVC_ARIADNE_FMT_H

#include <cstddef>
#include <string>
#include <vector>

namespace cvc::ariadne {

/// The program blocks a document whose dsl: is clew writes in clew (docs/CLEW.md): each is a text,
/// or a map or a list of texts (tests: is a map of them). The loader reads them so
/// (read_clew_fields), and fmt converts them.
inline constexpr const char *kClewProgramBlocks[] = {"functions",  "init",      "on_tick", "on_key",
                                                     "on_pointer", "on_signal", "tests"};

/// What fmt makes of a document's programs.
enum class fmt_to {
  keep, ///< each written again in the dialect it is in
  sexp, ///< all in s-expressions: no dsl: clew, no !clew tag
  clew, ///< the program blocks in clew, under dsl: clew; a !clew text stays clew
};

struct fmt_options {
  fmt_to to = fmt_to::keep;
  /// The file's columns: a text indented N columns is printed max(40, width - N) wide.
  std::size_t width = 100;
};

struct fmt_result {
  /// The document as fmt writes it: the input when nothing changed, or on an error.
  std::string text;
  /// Whether `text` differs from the input.
  bool changed = false;
  /// Texts left as written, each "<name>:<line>:<column>: <why>": a folded block, a plain or
  /// quoted text over several lines, an explicit indentation indicator, a text that does not read
  /// in its dialect. With fmt_to::keep the others are still written; converting, any one refuses
  /// the document (a text left in the old dialect would read as the new one), and `error` says so.
  std::vector<std::string> refused;
  /// Not empty: the document could not be formatted and nothing may be written. Its YAML does not
  /// parse, its dsl: is neither sexp nor clew, a text was refused while converting, or the result
  /// failed its check.
  std::string error;
};

/// `text`, an .ari document (`name` in messages), with its programs written again: the texts the
/// loader reads as programs (kClewProgramBlocks, and each text tagged !clew) go through
/// cvc::state_exec::convert_source, which keeps their `;` comments. Only those texts change, in
/// place, with the dsl: line when converting: YAML comments, key order, quoting and every other
/// field stay as they are, byte for byte. A literal block keeps its header (chomping included)
/// and indentation; a one-line text stays one line when it fits, quoted as it was (a plain one
/// single-quoted when YAML would read it as something else), and otherwise becomes a literal block
/// (`|`). With fmt_to::clew, dsl: clew goes after meta: (before the first key without one), or
/// replaces dsl: sexp, except in a theme document (only meta:, theme: and x- keys), which holds no
/// programs and would be no theme document with a dsl: line; with fmt_to::sexp, a `dsl: clew` line
/// goes (or its value becomes sexp when it has a comment) and each !clew tag is dropped. The result
/// is checked before it is returned: YAML must read it as the same document, every node, key, tag
/// and text as before but the dsl: line, the dropped tags and the texts written again, each of
/// which must read as intended.
fmt_result format_document(const std::string &text, const fmt_options &opts = {},
                           const std::string &name = "<string>");

/// `<program> fmt [--to sexp|clew] [--check] [--stdout] [--width N] FILE...`: format_document on
/// each file, written back in place when it changed. --check writes nothing and names each file
/// that would change; --stdout writes the one file's result to standard output. Exits 0; 1 when a
/// file failed, had a text refused, or (--check) would change; 2 for a bad command line.
int fmt_command(const std::vector<std::string> &args, const std::string &program);

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_FMT_H

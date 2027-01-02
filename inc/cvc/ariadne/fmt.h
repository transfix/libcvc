// fmt.h — `ari fmt`: a document's programs reformatted, or converted between s-expressions and
// clew, in its own text (docs/CLEW.md, "Converting a file"; state-exec-lang T1-5b).
#ifndef CVC_ARIADNE_FMT_H
#define CVC_ARIADNE_FMT_H

#include <cstddef>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace cvc::ariadne {

/// The program blocks a document whose dsl: is clew writes in clew (docs/CLEW.md): each is a text,
/// or a map or a list of texts (tests: is a map of them; the code inside a test written as a map or
/// as a list of steps is for_each_clew_test_field's). The loader reads them so (read_clew_fields),
/// and fmt converts them.
inline constexpr const char *kClewProgramBlocks[] = {"functions",  "init",      "on_tick", "on_key",
                                                     "on_pointer", "on_signal", "tests"};

/// The fields of a widget, a menu item, a key binding and a scene node that hold a program or a
/// predicate (the schema's $defs/program and $defs/predicate below the document's own blocks). A
/// document whose dsl: is clew writes them in clew too (docs/CLEW.md).
inline constexpr const char *kClewHandlerFields[] = {
    "on",          "on_activate",   "on_add",    "on_change",    "on_click",     "on_drag",
    "on_drag_end", "on_drag_start", "on_expand", "on_hover",     "on_hover_end", "on_link",
    "on_pick",     "on_remove",     "on_select", "visible_when", "enabled_when", "disabled_when"};

/// The blocks those fields are looked for under: the widget lists, the menus, the key bindings, the
/// scenes and their assets, and the widget and node templates. Every other block (state:, meta:,
/// data:, ...) holds data, read as written.
inline constexpr const char *kClewHandlerBlocks[] = {
    "menubar",     "windows", "overlays", "root",   "children", "context_menu", "main_window",
    "contributes", "keys",    "scene",    "scenes", "assets",   "prototypes",   "units"};

/// Whether `key` is one of kClewHandlerFields.
inline bool is_clew_handler_field(std::string_view key) {
  for (const char *f : kClewHandlerFields)
    if (key == f)
      return true;
  return false;
}

/// Calls f(text) for each handler text of `root`, a document (a YAML::Node: a template, so this
/// header needs no yaml-cpp): each text under one of kClewHandlerFields in a map anywhere below one
/// of kClewHandlerBlocks. The loader reads them as clew under dsl: clew (read_clew_fields), and fmt
/// converts them. A map or a list is walked once, by its place: an alias of one is not walked
/// again. A loop over a list, not a call a level (§6.7).
template <class Node, class F> void for_each_clew_handler(const Node &root, F &&f) {
  if (!root.IsMap())
    return;
  std::vector<Node> todo;
  for (const char *block : kClewHandlerBlocks)
    if (const Node b = root[block]; b)
      todo.push_back(b);
  std::set<std::size_t> walked;
  while (!todo.empty()) {
    const Node n = todo.back();
    todo.pop_back();
    if (const auto m = n.Mark();
        !m.is_null() && !walked.insert(static_cast<std::size_t>(m.pos)).second)
      continue;
    if (n.IsSequence()) {
      for (const auto &c : n)
        todo.push_back(c);
    } else if (n.IsMap()) {
      for (const auto &kv : n) {
        if (kv.second.IsScalar()) {
          if (kv.first.IsScalar() && is_clew_handler_field(kv.first.Scalar()))
            f(kv.second);
        } else {
          todo.push_back(kv.second);
        }
      }
    }
  }
}

/// Whether `s`, a wait: step's text, is a whole number, as the step reads one (a frame count, from
/// 0; a negative one is refused): a number, not code.
inline bool is_frame_count(std::string_view s) {
  std::size_t i = 0;
  while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\v' ||
                          s[i] == '\f' || s[i] == '\r'))
    ++i;
  if (i < s.size() && (s[i] == '+' || s[i] == '-'))
    ++i;
  const std::size_t digits = i;
  while (i < s.size() && s[i] >= '0' && s[i] <= '9')
    ++i;
  return i > digits && i == s.size();
}

/// Calls f(text) for each text in a test of `root`'s tests: that holds code, past the tests' own
/// texts (kClewProgramBlocks reads those): the run: of a test written as a map, and in a test
/// written as a list of steps (docs/ARIADNE.md §13, scripted input), a run: step's program, a
/// wait: step's until:, and a wait: that is an expression rather than a frame count. A step's other
/// fields (key:, type:, a target's id:, text: or cell:, a wait's text:, gone: or id:, frames:,
/// timeout:) hold names, text and numbers, read as written. The loader reads these texts as clew
/// under dsl: clew (read_clew_fields), and fmt converts them.
template <class Node, class F> void for_each_clew_test_field(const Node &root, F &&f) {
  if (!root.IsMap())
    return;
  const Node tests = root["tests"];
  if (!tests || !tests.IsMap())
    return;
  for (const auto &test : tests) {
    const Node t = test.second;
    if (t.IsMap()) {
      if (const Node run = t["run"]; run && run.IsScalar())
        f(run);
      continue;
    }
    if (!t.IsSequence())
      continue;
    for (const auto &step : t) {
      if (!step.IsMap() || step.size() != 1 || !step.begin()->first.IsScalar())
        continue;
      const std::string kind = step.begin()->first.Scalar();
      const Node v = step.begin()->second;
      if (kind == "run" && v.IsScalar()) {
        f(v);
      } else if (kind == "wait" && v.IsScalar()) {
        if (!is_frame_count(v.Scalar()))
          f(v);
      } else if (kind == "wait" && v.IsMap()) {
        if (const Node until = v["until"]; until && until.IsScalar())
          f(until);
      }
    }
  }
}

/// What fmt makes of a document's programs.
enum class fmt_to {
  keep, ///< each written again in the dialect it is in
  sexp, ///< all in s-expressions: no dsl: clew, no !clew tag
  clew, ///< the program blocks, handlers and tests' code in clew, under dsl: clew; a !clew text
        ///< stays clew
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
/// loader reads as programs (kClewProgramBlocks, each handler for_each_clew_handler finds, the code
/// in each test for_each_clew_test_field finds, and each text tagged !clew) go through
/// cvc::state_exec::convert_source, which keeps their `;` comments. Only those texts change, in
/// place, with the dsl: line when converting: YAML
/// comments, key order, quoting and every other field stay as they are, byte for byte. A literal
/// block keeps its header (chomping included) and indentation; a one-line text stays one line when
/// it fits, quoted as it was (a plain one single-quoted when YAML would read it as something
/// else), and otherwise becomes a literal block (`|`). With fmt_to::clew, dsl: clew goes after
/// meta: (before the first key without one), or replaces dsl: sexp; with fmt_to::sexp, a
/// `dsl: clew` line goes (or its value becomes sexp when it has a comment) and each !clew tag is
/// dropped. The result is checked before it is returned: YAML must read it as the same document,
/// every node, key, tag and text as before but the dsl: line, the dropped tags and the texts
/// written again, each of which must read as intended.
fmt_result format_document(const std::string &text, const fmt_options &opts = {},
                           const std::string &name = "<string>");

/// `<program> fmt [--to sexp|clew] [--check] [--stdout] [--width N] FILE...`: format_document on
/// each file, written back in place when it changed. --check writes nothing and names each file
/// that would change; --stdout writes the one file's result to standard output. Exits 0; 1 when a
/// file failed, had a text refused, or (--check) would change; 2 for a bad command line.
int fmt_command(const std::vector<std::string> &args, const std::string &program);

} // namespace cvc::ariadne

#endif // CVC_ARIADNE_FMT_H

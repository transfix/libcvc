// form_class.h — the coverage classifier: what each list of a parsed program is to the stackless
// evaluator (private to libcvc; coverage.h has the labels and the registry that calls this).
//
// It mirrors stackless_evaluator::step_init and the special forms' steps: which arguments of a
// special form are evaluated (code), which are read as syntax, which are quoted, and which forms
// are decisions with how many arms. special_form_of() picks the special form here as it does
// there, so the two cannot disagree on names; the switch in classify_program() names every
// special_form, so a new one does not compile quietly unclassified.
//
// A malformed form (one step_init refuses before it evaluates anything, such as (if c)) is
// labelled by position, as if it were well formed: its would-be code stays code, which never runs.
// `with-lock` is labelled a lock form by its name; at run time it is one only while the name is
// bound to the lock operations (a program that defines its own with-lock is rare, and unhandled).
#ifndef CVC_STATE_EXEC_FORM_CLASS_H
#define CVC_STATE_EXEC_FORM_CLASS_H

#include <cstdint>
#include <cvc/state/state_exec/coverage.h>
#include <span>
#include <string>
#include <vector>

namespace cvc::state_exec::detail {

/// A list of a classified program.
struct classified_list {
  list_ptr list;        ///< the list (who holds the result keeps it alive)
  std::uint32_t parent; ///< the index of the list it is in; coverage_registry::npos at top level
  list_class cls;
};

/// A function a classified program defines (a lambda, a defun or a class method).
struct classified_function {
  std::string name;                             ///< the defun's name, `Class.method`, or `lambda`
  std::uint32_t form = coverage_registry::npos; ///< the defining list's index
  std::uint32_t body = coverage_registry::npos; ///< its first body form's index; npos: an atom
};

struct classified_program {
  std::vector<classified_list> lists; ///< pre-order: a list comes before the lists in it
  std::vector<classified_function> functions;
};

/// Label every list reachable from `forms`, a program's top-level forms (code). Iterative: any
/// depth the parser reads, on a constant native stack. A list met twice (the parser never shares
/// one; a program's own data may) is listed once, where it is first met.
classified_program classify_program(std::span<const value_t> forms);

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_FORM_CLASS_H

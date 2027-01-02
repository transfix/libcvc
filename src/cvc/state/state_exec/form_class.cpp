// form_class.cpp — the coverage classifier (form_class.h).

#include "form_class.h"

#include "special_forms.h"

#include <string_view>
#include <unordered_set>

namespace cvc::state_exec::detail {

namespace {

constexpr std::uint32_t npos = coverage_registry::npos;

// Where a value sits, which decides what a list there is.
enum class place : std::uint8_t {
  code,           // evaluated: a list here is a form
  syntax,         // read, not evaluated; so is everything in it
  data,           // quoted; so is everything in it
  macro_template, // a defmacro body form; what it holds is data
  let_bindings,   // let's ((name value)...): syntax, each element a let_binding
  let_binding,    // (name value): syntax, its value code
  catch_clause,   // (catch (Type var) handler...): syntax, its handlers code
  finally_clause, // (finally cleanup...): syntax, its cleanup code
  method,         // a defclass method (name (params) body...): syntax, its body code
  place_form,     // <-'s (ref seg ...), (nth xs i) or (get-attr d k): syntax, its operands code
};

// A value still to be labelled. `function` names a function whose defining list (fills_body
// false) or first body form (true) this value is.
struct work {
  const value_t *value;
  place where;
  std::uint32_t parent;
  std::uint32_t function = npos;
  bool fills_body = false;
};

list_kind kind_at(place p) {
  switch (p) {
  case place::code:
    return list_kind::code;
  case place::data:
    return list_kind::data;
  case place::macro_template:
    return list_kind::macro_template;
  case place::syntax:
  case place::let_bindings:
  case place::let_binding:
  case place::catch_clause:
  case place::finally_clause:
  case place::method:
  case place::place_form:
    break;
  }
  return list_kind::syntax;
}

const symbol *symbol_of(const value_t &v) { return std::get_if<symbol>(&v.v); }

const std::vector<value_t> *list_of(const value_t &v) {
  const auto *lp = std::get_if<list_ptr>(&v.v);
  return lp && *lp ? lp->get() : nullptr;
}

// A list <- takes for a place whose operands it evaluates (assign_forms.cpp plan_assign): (ref seg
// ...), (at x i ...), (nth xs i) or (get-attr d k). Any other list is refused before anything is
// evaluated.
bool is_place_form(const value_t &v) {
  const auto *l = list_of(v);
  const symbol *head = l && !l->empty() ? symbol_of((*l)[0]) : nullptr;
  if (!head)
    return false;
  if (head->name == "ref")
    return l->size() > 1;
  if (head->name == "at")
    return l->size() > 2;
  return (head->name == "nth" || head->name == "get-attr") && l->size() == 3;
}

bool is_at(const std::vector<value_t> &l) {
  const symbol *head = l.empty() ? nullptr : symbol_of(l[0]);
  return head && head->name == "at";
}

// "catch" or "finally" for a try clause, else "" (exceptions.cpp's clause_head).
std::string_view clause_head(const value_t &v) {
  const auto *l = list_of(v);
  if (!l || l->empty())
    return {};
  const symbol *head = symbol_of((*l)[0]);
  if (head && (head->name == "catch" || head->name == "finally"))
    return head->name;
  return {};
}

// with-lock's arguments, as parse_lock_form reads them: KEY, then options (:exclusive, :shared
// and :if-available alone; :timeout, :else and :as each with a form after it), then the body.
void label_lock_form(const std::vector<value_t> &e, std::vector<place> &at) {
  const std::size_t n = e.size();
  // e[1] is KEY (code, as every argument is unless an option says otherwise).
  std::size_t i = 2;
  while (i < n) {
    const symbol *s = symbol_of(e[i]);
    if (!s || s->name.size() < 2 || s->name[0] != ':')
      break;
    const std::string &o = s->name;
    if (o == ":exclusive" || o == ":shared" || o == ":if-available") {
      i += 1;
    } else if (o == ":timeout" || o == ":else") {
      i += 2; // the form after it is code
    } else if (o == ":as") {
      if (i + 1 < n)
        at[i + 1] = place::syntax; // a symbol to bind; a list there is an error, not evaluated
      i += 2;
    } else {
      break; // an unknown option: a ValueError when it runs; what follows is labelled as body
    }
  }
}

} // namespace

classified_program classify_program(std::span<const value_t> forms) {
  classified_program out;
  std::unordered_set<const void *> seen;
  std::vector<work> todo;
  todo.reserve(64);
  for (std::size_t i = forms.size(); i-- > 0;)
    todo.push_back({&forms[i], place::code, npos});

  std::vector<place> at;         // the places of the current list's elements
  std::vector<std::uint32_t> fn; // per element: the function it is the first body form of, or
                                 // (a method) the defining list of; npos for none
  while (!todo.empty()) {
    const work w = todo.back();
    todo.pop_back();
    const auto *lp = std::get_if<list_ptr>(&w.value->v);
    if (!lp || !*lp || !seen.insert(lp->get()).second)
      continue;
    const std::vector<value_t> &e = **lp;
    const auto index = static_cast<std::uint32_t>(out.lists.size());
    if (w.function != npos)
      (w.fills_body ? out.functions[w.function].body : out.functions[w.function].form) = index;
    out.lists.push_back({*lp, w.parent, list_class{kind_at(w.where)}});

    const std::size_t n = e.size();
    at.assign(n, place::syntax);
    fn.assign(n, npos);
    switch (w.where) {
    case place::data:
    case place::macro_template:
      at.assign(n, place::data);
      break;
    case place::syntax:
      break;
    case place::let_bindings:
      at.assign(n, place::let_binding);
      break;
    case place::let_binding:
      if (n > 1)
        at[1] = place::code;
      break;
    case place::catch_clause:
      for (std::size_t i = 2; i < n; ++i)
        at[i] = place::code;
      break;
    case place::finally_clause:
      for (std::size_t i = 1; i < n; ++i)
        at[i] = place::code;
      break;
    case place::place_form:
      for (std::size_t i = 1; i < n; ++i)
        at[i] = place::code;
      if (n > 1 && is_at(e) && is_place_form(e[1]) && is_at(*list_of(e[1])))
        at[1] = place::place_form; // x[i] in x[i][j], a place as x[i, j] is
      break;
    case place::method:
      for (std::size_t i = 2; i < n; ++i)
        at[i] = place::code;
      if (n > 2)
        fn[2] = w.function; // the method's first body form
      break;
    case place::code: {
      if (n == 0)
        break;
      const symbol *head = symbol_of(e[0]);
      if (!head)
        break; // "invalid expression head": nothing in it is evaluated
      list_class &cls = out.lists.back().cls;
      const auto code_from = [&](std::size_t first) {
        for (std::size_t i = first; i < n; ++i)
          at[i] = place::code;
      };
      const auto decide = [&](decision_kind d, std::size_t arms) {
        cls.decision = d;
        cls.arms = static_cast<std::uint32_t>(arms);
      };
      // This list defines a function whose body starts at element `first_body`.
      const auto define = [&](std::string name, std::size_t first_body) {
        const auto f = static_cast<std::uint32_t>(out.functions.size());
        out.functions.push_back({std::move(name), index, npos});
        if (first_body < n)
          fn[first_body] = f;
      };
      switch (special_form_of(head->name)) {
      case special_form::none:
        code_from(1); // a call (a user macro's too): its arguments are evaluated
        if (head->name == "with-lock") {
          label_lock_form(e, at);
          decide(decision_kind::with_lock, 3);
        }
        break;
      case special_form::if_:
        code_from(1);
        decide(decision_kind::if_, 2);
        break;
      case special_form::and_:
        code_from(1);
        if (n > 1)
          decide(decision_kind::and_, n - 1);
        break;
      case special_form::or_:
        code_from(1);
        if (n > 1)
          decide(decision_kind::or_, n - 1);
        break;
      case special_form::while_:
        code_from(1);
        decide(decision_kind::while_, 2);
        break;
      case special_form::for_: // (for var collection body...)
        code_from(2);
        decide(decision_kind::for_, 2);
        break;
      case special_form::set: // (set var value)
        code_from(2);
        break;
      case special_form::assign: // (<- place value): a place form's operands are evaluated
        code_from(2);
        if (n > 1 && is_place_form(e[1]))
          at[1] = place::place_form;
        break;
      case special_form::assign_outer: // (<<- name value)
        code_from(2);
        break;
      case special_form::ref: // (ref seg ...)
        code_from(1);
        break;
      case special_form::incr: // (++ place): a place form's operands are evaluated
      case special_form::decr:
      case special_form::post_incr:
      case special_form::post_decr:
        code_from(2);
        if (n > 1 && is_place_form(e[1]))
          at[1] = place::place_form;
        break;
      case special_form::begin:
      case special_form::return_:
      case special_form::yield:
      case special_form::break_:
      case special_form::eval:
      case special_form::raise:
        code_from(1);
        break;
      case special_form::quote:
        for (std::size_t i = 1; i < n; ++i)
          at[i] = place::data;
        break;
      case special_form::root: // (root): its arguments are not looked at
        break;
      case special_form::lambda: // (lambda (params) body...)
        code_from(2);
        define("lambda", 2);
        break;
      case special_form::defun: { // (defun name (params) body...)
        code_from(3);
        const symbol *name = n > 1 ? symbol_of(e[1]) : nullptr;
        define(name ? name->name : std::string("defun"), 3);
        break;
      }
      case special_form::defmacro: // (defmacro name (params) body...)
        for (std::size_t i = 3; i < n; ++i)
          at[i] = place::macro_template;
        break;
      case special_form::let: // (let ((name value)...) body...)
        if (n > 1)
          at[1] = place::let_bindings;
        code_from(2);
        break;
      case special_form::super: // (super self method args...)
        if (n > 1)
          at[1] = place::code;
        code_from(3);
        break;
      case special_form::defclass: {
        // (defclass Name [Parent | (Parent)] (method (params) body...)...), as handle_defclass
        // reads it: a method is a non-empty list with a symbol head; anything else is skipped.
        std::size_t first_method = 2;
        if (n > 2) {
          const auto *pl = list_of(e[2]);
          if (symbol_of(e[2]) || (pl && pl->size() == 1 && symbol_of((*pl)[0])))
            first_method = 3;
        }
        const symbol *class_name = n > 1 ? symbol_of(e[1]) : nullptr;
        for (std::size_t i = first_method; i < n; ++i) {
          const auto *ml = list_of(e[i]);
          const symbol *method = ml && !ml->empty() ? symbol_of((*ml)[0]) : nullptr;
          if (!method)
            continue;
          at[i] = place::method;
          fn[i] = static_cast<std::uint32_t>(out.functions.size());
          out.functions.push_back(
              {(class_name ? class_name->name : std::string("?")) + "." + method->name, npos,
               npos});
        }
        break;
      }
      case special_form::try_: { // (try body... (catch (spec) handler...)... (finally cleanup...))
        std::size_t i = 1;
        while (i < n && clause_head(e[i]).empty())
          at[i++] = place::code;
        std::size_t catches = 0;
        for (; i < n; ++i) {
          const std::string_view h = clause_head(e[i]);
          if (h == "catch") {
            at[i] = place::catch_clause;
            ++catches;
          } else if (h == "finally") {
            at[i] = place::finally_clause;
          } // anything else after the body is a TypeError: syntax
        }
        decide(decision_kind::try_, 1 + catches);
        break;
      }
      }
      break;
    }
    }

    // Push e's elements, last first, so they come out in order. A method's element names the
    // function it defines; any other element with a function is that function's first body form.
    for (std::size_t i = n; i-- > 0;)
      todo.push_back({&e[i], at[i], index, fn[i], at[i] != place::method});
  }
  return out;
}

} // namespace cvc::state_exec::detail

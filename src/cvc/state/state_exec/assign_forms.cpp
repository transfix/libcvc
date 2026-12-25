// assign_forms.cpp — the syntax of <-, <<- and ref (assign_forms.h).
#include "assign_forms.h"

#include <cctype>
#include <cstring>
#include <cvc/state/state_exec/exceptions.h>
#include <string_view>

namespace cvc::state_exec::detail {
namespace {

const std::vector<value_t> *list_of(const value_t &v) {
  const auto *lp = std::get_if<list_ptr>(&v.v);
  return lp && *lp ? lp->get() : nullptr;
}

// The head of a list form, or "".
std::string_view head_of(const std::vector<value_t> &l) {
  const symbol *s = l.empty() ? nullptr : std::get_if<symbol>(&l[0].v);
  return s ? std::string_view(s->name) : std::string_view();
}

// A form whose value is a state read: a new value at each read, not the node.
bool is_state_read(std::string_view head) {
  return head == "ref" || head == "state-ref" || head == "state-get" || head == "state-data-get";
}

[[noreturn]] void bad_place(const value_t &place) {
  throw dsl_error("TypeError", "<-: can't assign to " + to_string(place) +
                                   ": a place is a name, a state node (@a.b or (ref seg ...)), "
                                   "x[i] ((at x i)), (nth list index) or (get-attr dict key)");
}

// "a.b" as a place: the state node is @a.b. A string is a value, not a place (Joe, 2026-12-20).
[[noreturn]] void string_place(const std::string &path) {
  bool token = !path.empty() && path[0] != '@';
  for (char c : path)
    token = token && c != '\0' &&
            (std::isalnum(static_cast<unsigned char>(c)) || std::strchr("_-+*/%<>=!?.&|#$^~:", c) ||
             static_cast<unsigned char>(c) >= 0x80);
  const std::string at = token ? "@" + path : "@" + to_string(value_t(path));
  throw dsl_error("TypeError", "<-: a string isn't a place: to write the state node, write " + at +
                                   " <- value, or (<- (ref " + to_string(value_t(path)) +
                                   ") value)");
}

// (nth xs i), (get-attr d k) or (at x i ...) as a place: its container, and the containers that
// container is taken from, down to the first that isn't itself an nth, get-attr or at form, may
// not be a state read or a quoted literal (docs/STATE_EXEC_DEVELOPER_GUIDE.md §2, "Places").
void check_container(const value_t &place, const value_t &container) {
  const value_t *c = &container;
  for (const std::vector<value_t> *l = list_of(*c); l; l = list_of(*c)) {
    const std::string_view head = head_of(*l);
    if (((head == "nth" || head == "get-attr") && l->size() == 3) ||
        (head == "at" && l->size() >= 3)) {
      c = &(*l)[1];
      continue;
    }
    if (is_state_read(head))
      throw dsl_error("TypeError",
                      "<-: " + to_string(place) + " would change a copy: " + to_string(*c) +
                          " reads the state tree, which returns a new value at each read, so "
                          "the node would not change. Read it into a name, change that, and "
                          "write it back with <-");
    if (head == "quote")
      throw dsl_error("TypeError", "<-: " + to_string(place) +
                                       " would change the program: " + to_string(*c) +
                                       " is a quoted literal, the program's own list. Build the "
                                       "value with list or dict instead");
    return;
  }
}

} // namespace

assign_plan plan_assign(std::span<const value_t> args) {
  if (args.size() != 2)
    throw dsl_error("TypeError", "<-: expected a place and a value, got " +
                                     std::to_string(args.size()) + " arguments");
  const value_t &place = args[0];
  assign_plan plan;
  if (const auto *name = std::get_if<symbol>(&place.v)) {
    plan.name = name;
    return plan;
  }
  if (const auto *path = std::get_if<std::string>(&place.v))
    string_place(*path);
  const std::vector<value_t> *l = list_of(place);
  if (!l)
    bad_place(place);
  const std::string_view head = head_of(*l);
  const std::span<const value_t> operands(l->data() + 1, l->size() - 1);
  if (head == "ref") {
    check_ref(operands);
    plan.callee = kStatePut;
  } else if (head == "at") {
    if (operands.size() < 2)
      throw dsl_error("TypeError", "<-: " + to_string(place) +
                                       ": at takes what it indexes and an index or more");
    check_container(place, operands[0]);
    plan.callee = kSetAt;
  } else if (head == "nth" || head == "get-attr") {
    if (operands.size() != 2)
      throw dsl_error("TypeError",
                      "<-: " + to_string(place) + ": " + std::string(head) + " takes " +
                          (head == "nth" ? "a list and an index" : "a dict and a key"));
    check_container(place, operands[0]);
    plan.callee = head == "nth" ? kSetNth : kSetAttr;
  } else {
    bad_place(place);
  }
  plan.operands = operands;
  return plan;
}

const symbol &assign_outer_name(std::span<const value_t> args) {
  if (args.size() != 2)
    throw dsl_error("TypeError", "<<-: expected a name and a value, got " +
                                     std::to_string(args.size()) + " arguments");
  const auto *name = std::get_if<symbol>(&args[0].v);
  if (!name)
    throw dsl_error("TypeError", "<<-: the place must be a name, not " + to_string(args[0]));
  return *name;
}

void check_ref(std::span<const value_t> args) {
  if (args.empty())
    throw dsl_error("TypeError", "ref: expected a path, in one segment or more");
}

std::string join_state_path(std::span<const value_t> segments, const char *form) {
  std::string path;
  for (std::size_t i = 0; i < segments.size(); ++i) {
    if (i)
      path += '.';
    const value_t &s = segments[i];
    if (const auto *text = std::get_if<std::string>(&s.v))
      path += *text;
    else if (const auto *n = std::get_if<int64_t>(&s.v))
      path += std::to_string(*n);
    else
      throw dsl_error("TypeError", std::string(form) +
                                       ": a path segment is a string or an integer, not " +
                                       s.type_name() + ": " + to_string(s));
  }
  return path;
}

void assign_outer(environment &env, const std::string &name, value_t v, exec_context *ctx) {
  for (environment *scope = env.outer.get(); scope; scope = scope->outer.get()) {
    if (!scope->bindings.count(name))
      continue;
    if (scope->frozen)
      throw dsl_error("RuntimeError", "<<-: '" + name +
                                          "' is a built-in, bound in a read-only scope; "
                                          "(<- " +
                                          name + " ...) shadows it in this scope instead");
    if (ctx)
      scope->set(name, std::move(v), *ctx);
    else
      scope->set(name, std::move(v));
    return;
  }
  throw dsl_error("NameError", "<<-: no enclosing scope binds '" + name +
                                   "'; bind it with <- in the scope that should hold it");
}

} // namespace cvc::state_exec::detail

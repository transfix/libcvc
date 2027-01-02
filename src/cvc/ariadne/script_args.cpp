// A script's command line — see inc/cvc/ariadne/script_args.h.

#include <boost/any.hpp>
#include <cstdint>
#include <cvc/ariadne/script_args.h>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>       // builtins::register_fn
#include <cvc/state/state_exec/exceptions.h>     // dsl_error
#include <cvc/state/state_exec/scheduler_base.h> // kill, list_processes, current_pid
#include <utility>

namespace cvc {
namespace ariadne {

namespace se = cvc::state_exec;

namespace {

[[noreturn]] void refuse(const char *cls, const std::string &what) {
  throw se::dsl_error(cls, "parse-args: " + what);
}

// A name, a type or a key: a symbol or a string. Null for anything else.
const std::string *word_of(const se::value_t &v) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return s;
  if (const auto *y = std::get_if<se::symbol>(&v.v))
    return &y->name;
  return nullptr;
}

// A default's text, as an args: block's default is written: a string as it is, a number as it
// reads, a bool as true or false. False for any other value.
bool default_text(const se::value_t &v, std::string &out) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    out = *s;
  else if (const auto *b = std::get_if<bool>(&v.v))
    out = *b ? "true" : "false";
  else if (const auto *i = std::get_if<int64_t>(&v.v))
    out = std::to_string(*i);
  else if (const auto *d = std::get_if<double>(&v.v))
    out = se::format_number_shortest(*d);
  else
    return false;
  return true;
}

// The run ends: every other process of it is killed, then the caller's own, whose step is over
// once the native call returns (scheduler: a process that killed itself is released after its
// step, and nothing more of it runs).
void end_run(se::scheduler_base &sched) {
  const int self = sched.current_pid();
  for (const se::process_info &p : sched.list_processes())
    if (p.pid != self)
      sched.kill(p.pid); // false for one already finished
  if (self >= 0)
    sched.kill(self);
}

// The dict publish_document_args put on `args` at the tree's root, copied: the script gets its
// own, and the read-only node's stays as it was published.
se::value_t published_args(cvc::app &app) {
  const boost::any d = cvc::state::instance(app)("args").data();
  if (const se::value_t *v = boost::any_cast<se::value_t>(&d))
    if (const auto *dict = std::get_if<se::dict_ptr>(&v->v); dict && *dict)
      return se::make_dict(**dict);
  return se::make_dict();
}

} // namespace

void publish_script_argv(cvc::app &app, const ScriptArgs &script) {
  publish_document_args(app, "", script.argv, nullptr, nullptr);
}

std::vector<ArgSpec> script_arg_specs(std::span<const se::value_t> entries) {
  std::vector<ArgSpec> out;
  for (const se::value_t &e : entries) {
    const auto *list = std::get_if<se::list_ptr>(&e.v);
    if (!list || !*list || (*list)->empty())
      refuse("TypeError", "an argument is a list, its name first, not " + se::to_string(e));
    const std::vector<se::value_t> &items = **list;
    const std::string *name = word_of(items[0]);
    if (!name)
      refuse("TypeError",
             "an argument's name is a symbol or a string, not " + se::to_string(items[0]));
    ArgSpec spec;
    spec.name = *name;
    if (std::string why = check_arg_name(spec.name, out); !why.empty())
      refuse("ValueError", "args: " + why);
    const std::string where = "args." + spec.name + ": ";
    // Its type, second, unless the keys start there: (n int default 1), (n default 1) or (n).
    std::size_t at = 1;
    if (items.size() > 1) {
      const std::string *type = word_of(items[1]);
      if (type && arg_type_named(*type, spec.type))
        at = 2;
      else if (items.size() % 2 == 0) // (n integer ...): a type, but none of the four
        refuse("ValueError", where + "unknown type '" + (type ? *type : se::to_string(items[1])) +
                                 "' (string, bool, int or float)");
    }
    for (; at < items.size(); at += 2) {
      const std::string *key = word_of(items[at]);
      if (!key)
        refuse("TypeError",
               where + "a key is a symbol or a string, not " + se::to_string(items[at]));
      if (at + 1 >= items.size())
        refuse("ValueError", where + *key + " has no value");
      const se::value_t &v = items[at + 1];
      if (*key == "default") {
        if (!default_text(v, spec.default_value))
          refuse("TypeError",
                 where + "default is a string, an int, a float or a bool, not " + se::to_string(v));
        spec.has_default = true;
      } else if (*key == "help") {
        const auto *s = std::get_if<std::string>(&v.v);
        if (!s)
          refuse("TypeError", where + "help is a string, not " + se::to_string(v));
        spec.help = *s;
      } else if (*key == "required" || *key == "positional") {
        const auto *b = std::get_if<bool>(&v.v);
        if (!b)
          refuse("TypeError", where + *key + " is #t or #f, not " + se::to_string(v));
        (*key == "required" ? spec.required : spec.positional) = *b;
      } else {
        refuse("ValueError",
               where + "unknown key '" + *key + "' (default, help, required or positional)");
      }
    }
    std::string note; // a default on a required argument: legal, and nothing to say here
    if (std::string why = check_arg_rules(spec, out, note); !why.empty())
      refuse("ValueError", where + why);
    out.push_back(std::move(spec));
  }
  return out;
}

void bind_parse_args(cvc::app &app, const se::environment_ptr &env, se::scheduler_base &sched,
                     ScriptArgs &script) {
  se::builtins::register_fn(
      env, "parse-args", [&app, &sched, &script](se::call_args args) -> se::value_t {
        std::span<const se::value_t> entries = args.span();
        std::string description;
        if (!entries.empty())
          if (const auto *s = std::get_if<std::string>(&entries.front().v)) {
            description = *s;
            entries = entries.subspan(1);
          }
        const std::vector<ArgSpec> spec = script_arg_specs(entries);
        const DocumentArgs parsed = parse_document_args(spec, script.argv);
        if (parsed.help || !parsed.errors.empty()) {
          ScriptArgs::Exit exit;
          exit.help = parsed.help; // --help wins, as it does for a document
          for (const std::string &e : parsed.errors)
            exit.what += (exit.what.empty() ? "" : "; ") + e;
          exit.usage = format_document_usage(script.invocation, description, spec);
          script.exit = std::move(exit);
          end_run(sched);
          return se::value_t();
        }
        publish_document_args(app, "", script.argv, &spec, &parsed);
        return published_args(app);
      });
}

} // namespace ariadne
} // namespace cvc

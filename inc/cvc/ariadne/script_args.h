// A script's command line: the arguments `cvc exec` passes the script it runs, and parse-args.
//
// Everything after the script (`cvc exec -f greet.clew Ada --times 2`, or `cvc exec -e '...' a b`)
// is the script's, as with `python script.py args` and a document's argv (doc_args.h). The host
// publishes them at the tree's root before the script runs, as a runtime publishes a document's:
//
//   argv   read-only; its data is a DSL list of the strings as given, its value the same strings
//          joined by spaces: (state-data-get "argv"), and @argv for the joined text
//
// (parse-args [description] entry ...) declares the arguments the script takes, as an args: block
// declares a document's, and parses argv against them with parse_document_args. Each entry is a
// list, the argument's name and its type, then the args: entry's other keys as pairs:
//
//   (parse-args "Say hello to someone."
//     '(name string positional #t required #t help "who to greet")
//     '(times int default 1 help "how many times"))
//
// A name, a type and a key may be a symbol or a string; the type is string, bool, int or float,
// and may be left out (string). The keys are default (a string, an int, a float or a bool),
// help (a string), required and positional (a bool). The entries are checked as an args: block's
// are (check_arg_name, check_arg_rules), and a bad one raises ValueError or TypeError: the
// script's mistake, not its user's.
//
// It returns a dict, name -> typed value, of each argument given or with a default, and publishes
// args and args.<name> next to argv as publish_document_args does. --help or -h asks for the usage
// format_document_usage builds, and arguments that don't match are an error: either way the run
// ends there, the script's process and every other one of the run killed, and ScriptArgs::exit
// says what the host prints (the usage on stdout and exit status 0, or the errors and the usage on
// stderr and status 2).
#pragma once

#include <cvc/ariadne/doc_args.h>
#include <cvc/state/state_exec/types.h>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cvc {
class app;
namespace state_exec {
class scheduler_base;
}
namespace ariadne {

struct ScriptArgs {
  std::string invocation;        // the usage's command: "cvc exec -f greet.clew"
  std::vector<std::string> argv; // the script's arguments, as given

  // Set by parse-args when it ends the run: --help (`help`, the usage on stdout, status 0) or
  // arguments that don't match its entries (`what` lists the errors; they and the usage go to
  // stderr, status 2).
  struct Exit {
    bool help = false;
    std::string what;  // the errors, "; " between them
    std::string usage; // format_document_usage's text
  };
  std::optional<Exit> exit;
};

// argv at the root of `app`'s tree, read-only (publish_document_args with no spec). Call it before
// the script runs.
void publish_script_argv(cvc::app &app, const ScriptArgs &script);

// The entries of a parse-args call (each a list, as above) as an args: block's specs, checked as
// its entries are. Throws dsl_error (ValueError or TypeError, "parse-args: ...") for a bad one.
std::vector<ArgSpec> script_arg_specs(std::span<const cvc::state_exec::value_t> entries);

// Bind (parse-args [description] entry ...) in `env`, over `script` and the scheduler `sched` that
// runs the script, which kills the run's processes when the arguments end it. Both, and `app`,
// must outlive the processes that may call it.
void bind_parse_args(cvc::app &app, const cvc::state_exec::environment_ptr &env,
                     cvc::state_exec::scheduler_base &sched, ScriptArgs &script);

} // namespace ariadne
} // namespace cvc

// (parse text [dialect]): DSL text read as code, a slice at a time, as a data job ("Deep data on
// the executor" in docs/STATE_EXEC_GRAMMAR.md). With eval it is "evaluate this string", which the
// exec console needs to run an entry and report a syntax error where it is (SDK-9,
// docs/roadmap/VOLROVER-TEXMOL-APPS-ROADMAP.md §7.3). It reads with script_reader, the reader a
// scheduler uses for a script read inside its process, so text parses here exactly as a program
// does. It adds nothing a program could not already do: spawn takes text and runs it.

#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/parser.h>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace cvc::state_exec {

namespace {

// The text's forms, a slice of budget tokens per step; a syntax error is a ParseError with the
// `line` and `col` of the error (exceptions.cpp maps parse_error).
class parse_text_job final : public data_job {
public:
  parse_text_job(std::string text, text_dialect dialect)
      : reader_(std::make_unique<script_reader>(std::move(text), options(dialect))) {}

  bool step(std::size_t budget) override {
    eval_deadline_check(ctx_, "parse");
    if (!noted_) { // the forms take about what the text does
      eval_alloc_check(ctx_, reader_->source().size(), "parse");
      noted_ = true;
    }
    const bool done = reader_->step(budget == 0 ? std::numeric_limits<std::size_t>::max() : budget);
    nodes_ += done ? reader_->source().size() / kDataNodeBytes + 1 : budget;
    return done;
  }

  // One form as it is; several (or none) in a begin, as a program's top level runs them.
  value_t result() override {
    std::vector<value_t> &forms = reader_->forms();
    if (forms.size() == 1)
      return std::move(forms.front());
    std::vector<value_t> all;
    all.reserve(forms.size() + 1);
    all.emplace_back(symbol{"begin"});
    for (value_t &f : forms)
      all.push_back(std::move(f));
    return make_list(std::move(all));
  }

  std::size_t held_bytes() const override { return sizeof(*this) + reader_->source().capacity(); }

private:
  static parse_options options(text_dialect dialect) {
    parse_options o;
    o.dialect = dialect;
    return o;
  }

  std::unique_ptr<script_reader> reader_; // it views its own copy of the text: held by pointer
  bool noted_ = false;
};

} // namespace

std::unique_ptr<data_job> make_parse_job(std::string text, text_dialect dialect) {
  return std::make_unique<parse_text_job>(std::move(text), dialect);
}

value_t builtin_parse(call_args args) {
  if (args.size() < 1 || args.size() > 2)
    throw dsl_error("TypeError",
                    "parse: expected 1 or 2 argument(s), got " + std::to_string(args.size()));
  const auto *s = std::get_if<std::string>(&args[0].v);
  if (!s)
    throw dsl_error("TypeError", "parse: expected a string, got " + args[0].type_name());
  text_dialect dialect = text_dialect::sexp;
  if (args.size() == 2) {
    const auto *name = std::get_if<std::string>(&args[1].v);
    if (!name)
      throw dsl_error("TypeError", "parse: expected a dialect, \"sexp\" or \"clew\", got " +
                                       args[1].type_name());
    if (*name == "clew")
      dialect = text_dialect::clew;
    else if (*name != "sexp")
      throw dsl_error("ValueError",
                      "parse: unknown dialect \"" + *name + "\": expected \"sexp\" or \"clew\"");
  }
  return run_data_job(args.context(), make_parse_job(*s, dialect));
}

} // namespace cvc::state_exec

// (parse text): DSL text read as code, a slice at a time, as a data job ("Deep data on the
// executor" in docs/STATE_EXEC_GRAMMAR.md). With eval it is "evaluate this string", which the exec
// console needs to run an entry and report a syntax error where it is (SDK-9,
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
  explicit parse_text_job(std::string text)
      : reader_(std::make_unique<script_reader>(std::move(text), parse_options{})) {}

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
  std::unique_ptr<script_reader> reader_; // it views its own copy of the text: held by pointer
  bool noted_ = false;
};

} // namespace

std::unique_ptr<data_job> make_parse_job(std::string text) {
  return std::make_unique<parse_text_job>(std::move(text));
}

value_t builtin_parse(call_args args) {
  if (args.size() != 1)
    throw dsl_error("TypeError",
                    "parse: expected 1 argument(s), got " + std::to_string(args.size()));
  const auto *s = std::get_if<std::string>(&args[0].v);
  if (!s)
    throw dsl_error("TypeError", "parse: expected a string, got " + args[0].type_name());
  return run_data_job(args.context(), make_parse_job(*s));
}

} // namespace cvc::state_exec

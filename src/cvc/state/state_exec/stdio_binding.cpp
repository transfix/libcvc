// IO-2 (stdio_binding.h, stdio_pump.h): the stdio names, the binding's dict and spawn-opts'
// parsing, and the scheduler-thread core an edge drives. Stubs: the tests come first.

#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/stdio_binding.h>
#include <cvc/state/state_exec/stdio_pump.h>

namespace cvc::state_exec {

const char *to_string(stdio_name n) noexcept {
  switch (n) {
  case stdio_name::in:
    return "stdin";
  case stdio_name::out:
    return "stdout";
  case stdio_name::err:
    return "stderr";
  }
  return "stdout";
}

bool parse_stdio_name(std::string_view s, stdio_name &out) noexcept {
  if (s.size() != 5 && s.size() != 6)
    return false;
  if (s == "stdin")
    out = stdio_name::in;
  else if (s == "stdout")
    out = stdio_name::out;
  else if (s == "stderr")
    out = stdio_name::err;
  else
    return false;
  return true;
}

channel_flow_policy default_stdio_policy(stdio_name) noexcept { return {}; }

std::string stdio_payload(const value_t &) { return {}; }

value_t stdin_envelope(const std::string &, value_t) { return value_t(); }

stdio_pump::stdio_pump(scheduler_base &sched, keys_t keys)
    : sched_(sched), keys_(std::move(keys)) {}

bool stdio_pump::stdin_used() const { return false; }

std::size_t stdio_pump::feed(std::deque<value_t> &) { return 0; }

bool stdio_pump::end_stdin(const std::string &, const std::string &) { return false; }

std::vector<value_t> stdio_pump::drain(stdio_name, std::size_t) { return {}; }

bool stdio_pump::pending(stdio_name) const { return false; }

bool stdio_pump::close_out(stdio_name, const std::string &, const std::string &) { return false; }

bool stdio_pump::release() { return false; }

value_t stdio_dict(const stdio_ptr &) { return value_t(); }

stdio_ptr parse_spawn_stdio(intrinsics_context *, const value_t &, const stdio_ptr &parent,
                            const char *) {
  return parent;
}

native_fn make_stdio_print(intrinsics_context *, stdio_name, print_sink unbound) {
  return make_print(std::move(unbound));
}

} // namespace cvc::state_exec

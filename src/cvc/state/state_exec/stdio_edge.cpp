// The OS half of a host's stdio edge (stdio_edge.h). IO-2b red: the interface its tests need,
// not yet built.

#include <cvc/state/state_exec/stdio_edge.h>

#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/stdio_pump.h>

namespace cvc::state_exec {

stdio_splitter::stdio_splitter(bool bytes, std::size_t max, bool console)
    : bytes_(bytes), max_(max), console_(console) {}
bool stdio_splitter::feed(std::string_view, std::vector<std::string> &) { return true; }
std::optional<std::string> stdio_splitter::finish() { return std::nullopt; }

std::string terminal_escaper::feed(std::string_view chunk) { return std::string(chunk); }
std::string terminal_escaper::finish() { return std::string(); }

struct stdio_edge::shared {
  stdio_edge_options o;
};

stdio_edge::stdio_edge(stdio_edge_options options) : s_(std::make_shared<shared>()) {
  s_->o = std::move(options);
}
stdio_edge::~stdio_edge() = default;
const stdio_edge_options &stdio_edge::options() const noexcept { return s_->o; }
void stdio_edge::set_wake(std::function<void()>) {}
void stdio_edge::start_reader() {}
bool stdio_edge::reader_started() const { return false; }
std::size_t stdio_edge::take_input(std::deque<std::string> &) { return 0; }
bool stdio_edge::input_ended() const { return true; }
std::size_t stdio_edge::input_held() const { return 0; }
std::size_t stdio_edge::room(stdio_name) const { return 0; }
bool stdio_edge::write(stdio_name, std::string_view) { return false; }
bool stdio_edge::gone(stdio_name) const { return false; }
std::size_t stdio_edge::queued(stdio_name) const { return 0; }
void stdio_edge::flush() {}
bool stdio_edge::terminal(stdio_name) const { return false; }
std::uint64_t stdio_edge::lost_bytes() const { return 0; }
void stdio_edge::shutdown() {}

std::uint64_t run_with_stdio(scheduler &sched, stdio_pump &, stdio_edge &) {
  return sched.run_steps(std::nullopt, 2.0);
}

} // namespace cvc::state_exec

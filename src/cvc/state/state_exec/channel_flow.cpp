// IO-1 channel flow (channel_flow.h). Stubs: the tests come first.
#include <cvc/state/state_exec/channel_flow.h>

namespace cvc::state_exec {

const char *to_string(channel_full) noexcept { return ""; }

std::optional<channel_full> parse_channel_full(std::string_view) noexcept { return std::nullopt; }

bool parse_channel_capacity(std::string_view, std::size_t &, bool &, std::string &error) {
  error = "not yet";
  return false;
}

bool is_channel_close_code(std::string_view) noexcept { return false; }

namespace detail {

std::size_t message_bytes(const value_t &) noexcept { return 0; }

std::string send_wait_key(const std::string &key) { return key + "#send"; }

bool channel_table::fits(const entry &, std::size_t, std::size_t) noexcept { return true; }

void channel_table::park(const std::string &key, parked) { parked_[0] = key; }

bool channel_table::any_under(const std::string &) const { return false; }

bool channel_table::any_under(std::span<const std::string>) const { return false; }

} // namespace detail
} // namespace cvc::state_exec

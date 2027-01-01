// IO-2 (stdio_binding.h, stdio_pump.h): the stdio names, design 6.4's default policies, and the
// scheduler-thread core an edge drives. The intrinsics (print, eprint, read-line, (stdio),
// spawn-opts) are intrinsics.cpp's.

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

channel_flow_policy default_stdio_policy(stdio_name n) noexcept {
  return {kStdioCapacityBytes, true,
          n == stdio_name::err ? channel_full::drop : channel_full::wait};
}

std::optional<std::string_view> stdio_key_root(std::string_view key) noexcept {
  const std::size_t dot = key.rfind('.');
  if (!is_stdio_name(dot == std::string_view::npos ? key : key.substr(dot + 1)))
    return std::nullopt;
  if (dot == std::string_view::npos)
    return std::string_view();
  constexpr std::string_view kChannels = ".channels";
  const std::string_view head = key.substr(0, dot);
  if (head.size() <= kChannels.size() || !head.ends_with(kChannels))
    return std::nullopt;
  return head.substr(0, head.size() - kChannels.size());
}

value_t stdio_sent_on(const value_t &msg, const std::string &key) {
  const dict_ptr *d = std::get_if<dict_ptr>(&msg.v);
  std::vector<std::pair<std::string, value_t>> out;
  if (d && *d)
    for (const auto &[k, v] : **d)
      out.emplace_back(k, k == "path" ? value_t(key) : v);
  else
    out = {{"status", value_t(std::string("delivered"))}, {"path", value_t(key)}, {"payload", msg}};
  return make_dict(std::move(out));
}

std::string stdio_payload(const value_t &msg) {
  const value_t *v = &msg;
  if (const auto *d = std::get_if<dict_ptr>(&msg.v)) {
    v = nullptr;
    if (*d)
      for (const auto &[k, field] : **d)
        if (k == "payload") {
          v = &field;
          break;
        }
    if (!v)
      return to_string(msg);
  }
  if (const auto *s = std::get_if<std::string>(&v->v))
    return *s;
  if (const auto *b = std::get_if<bytes_value>(&v->v))
    return b->data;
  return to_string(*v);
}

std::optional<std::string> stdio_scope(const value_t &msg) {
  if (const auto *d = std::get_if<dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, field] : **d)
      if (k == "scope")
        if (const auto *s = std::get_if<std::string>(&field.v))
          return *s;
  return std::nullopt;
}

value_t stdin_envelope(const std::string &key, value_t payload) {
  const bool binary = std::holds_alternative<bytes_value>(payload.v);
  return make_dict(
      {{"status", value_t(std::string("delivered"))},
       {"path", value_t(key)},
       {"content_type", value_t(std::string(binary ? "application/octet-stream" : "text/plain"))},
       {"payload", std::move(payload)}});
}

namespace {
// A held stdin message as it is posted: an envelope as it is, a string or bytes in one.
value_t as_envelope(const std::string &key, value_t m) {
  if (std::holds_alternative<dict_ptr>(m.v))
    return m;
  return stdin_envelope(key, std::move(m));
}
} // namespace

stdio_pump::stdio_pump(scheduler_base &sched, keys_t keys)
    : sched_(sched), keys_(std::move(keys)),
      binding_(std::make_shared<const stdio_binding>(
          keys_.in.empty() ? stdio_slot::null(true) : stdio_slot::channel(keys_.in, true),
          stdio_slot::channel(keys_.out, true), stdio_slot::channel(keys_.err, true))) {}

bool stdio_pump::stdin_used() const {
  if (keys_.in.empty())
    return false;
  if (binding_->used(stdio_name::in))
    return true;
  // A rebuilt binding marks its own copy, never ours; but its first use declared the key's policy
  // (use_slot), and a receiver waiting counts whatever binding it came through.
  const channel_stats st = sched_.get_channel_stats(keys_.in);
  return st.declared || st.receivers > 0;
}

bool stdio_pump::waits_on_edge(const process_info &p) const {
  if (p.status != process_status::waiting || !p.waiting_on)
    return false;
  // As process_info says a wait: "msg <key>" for a receive, "send <key>" for a parked sender.
  const std::string &on = *p.waiting_on;
  const auto is = [&on](const char *verb, std::size_t verb_size, const std::string &key) {
    return on.size() == verb_size + key.size() && on.compare(0, verb_size, verb) == 0 &&
           on.compare(verb_size, key.size(), key) == 0;
  };
  // A read of stdin ends with a message or the input's end (end_stdin); a print parked on stdout
  // or stderr with the writer's room (drain) or its consumer gone (close_out).
  return is("msg ", 4, keys_.in) || is("send ", 5, keys_.out) || is("send ", 5, keys_.err);
}

std::size_t stdio_pump::feed(std::deque<value_t> &held) {
  if (keys_.in.empty())
    held.clear(); // no stdin: nobody reads it
  if (held.empty())
    return 0;
  // Fed before a program's first use: stdin gets its policy now, so what does not fit stays held
  // rather than past the undeclared rule's cap.
  if (binding_->mark_used(stdio_name::in))
    sched_.declare_channel(keys_.in, default_stdio_policy(stdio_name::in));
  std::size_t moved = 0;
  while (!held.empty()) {
    value_t msg = as_envelope(keys_.in, held.front());
    switch (sched_.check_send(keys_.in, detail::message_bytes(msg))) {
    case send_gate::closed:
      held.clear(); // a program closed its stdin: nothing more is read
      return moved;
    case send_gate::open:
      break;
    case send_gate::full:
    case send_gate::park:
      return moved; // no room: it stays held until a receive makes some
    }
    held.pop_front();
    sched_.deliver_to_receivers(keys_.in, msg);
    ++moved;
  }
  return moved;
}

bool stdio_pump::end_stdin(const std::string &code, const std::string &reason) {
  return !keys_.in.empty() && sched_.close_channel(keys_.in, code, reason) == 1;
}

std::vector<value_t> stdio_pump::drain(stdio_name n, std::size_t max_bytes) {
  std::vector<value_t> out;
  const std::string &k = key(n);
  std::size_t taken = 0;
  while (out.empty() || taken < max_bytes) {
    std::optional<value_t> m = sched_.pop_pending_message(k);
    if (!m)
      break;
    taken += detail::message_bytes(*m);
    out.push_back(std::move(*m));
  }
  return out;
}

bool stdio_pump::pending(stdio_name n) const { return sched_.pending_message_count(key(n)) > 0; }

bool stdio_pump::close_out(stdio_name n, const std::string &code, const std::string &reason) {
  return sched_.close_channel(key(n), code, reason) == 1;
}

bool stdio_pump::release() {
  bool all = true;
  for (const std::string *k : {&keys_.in, &keys_.out, &keys_.err})
    all = (k->empty() || sched_.release_channel(*k)) && all;
  return all;
}

} // namespace cvc::state_exec

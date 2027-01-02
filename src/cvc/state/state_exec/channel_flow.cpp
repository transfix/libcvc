// IO-1 channel flow (channel_flow.h): the policy's text forms, a message's bytes, and the table a
// scheduler keeps for the keys that have a policy or an end.
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cvc/state/state_exec/channel_flow.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <string>

namespace cvc::state_exec {

const char *to_string(channel_full f) noexcept {
  switch (f) {
  case channel_full::drop:
    return "drop";
  case channel_full::refuse:
    return "refuse";
  case channel_full::wait:
    return "wait";
  }
  return "drop";
}

std::optional<channel_full> parse_channel_full(std::string_view s) noexcept {
  if (s == "drop")
    return channel_full::drop;
  if (s == "refuse")
    return channel_full::refuse;
  if (s == "wait")
    return channel_full::wait;
  return std::nullopt;
}

bool parse_channel_capacity(std::string_view s, std::size_t &capacity, bool &bytes,
                            std::string &error) {
  const auto space = [](char c) { return std::isspace(static_cast<unsigned char>(c)) != 0; };
  while (!s.empty() && space(s.front()))
    s.remove_prefix(1);
  while (!s.empty() && space(s.back()))
    s.remove_suffix(1);
  std::size_t digits = 0;
  while (digits < s.size() && std::isdigit(static_cast<unsigned char>(s[digits])))
    ++digits;
  if (digits == 0) {
    error = "is not a whole number of messages, or of bytes with a unit (B, KiB, MiB, GiB)";
    return false;
  }
  std::uint64_t n = 0;
  const auto [end, ec] = std::from_chars(s.data(), s.data() + digits, n);
  if (ec != std::errc() || end != s.data() + digits) {
    error = "is too large";
    return false;
  }
  std::string_view unit = s.substr(digits);
  while (!unit.empty() && space(unit.front()))
    unit.remove_prefix(1);
  std::uint64_t scale = 1;
  bool in_bytes = false;
  if (unit.empty()) {
    in_bytes = false;
  } else if (unit == "B") {
    in_bytes = true;
  } else if (unit == "KiB") {
    in_bytes = true;
    scale = std::uint64_t{1} << 10;
  } else if (unit == "MiB") {
    in_bytes = true;
    scale = std::uint64_t{1} << 20;
  } else if (unit == "GiB") {
    in_bytes = true;
    scale = std::uint64_t{1} << 30;
  } else {
    error = "has the unit '" + std::string(unit) + "' (B, KiB, MiB or GiB, or none for messages)";
    return false;
  }
  if (n == 0) {
    error = "is 0 (a channel holds at least one message)";
    return false;
  }
  const std::uint64_t most = in_bytes ? kMaxChannelBytes : kMaxChannelMessages;
  if (n > most / scale) {
    error = in_bytes ? "is more than 1 GiB" : "is more than 1048576 messages";
    return false;
  }
  capacity = static_cast<std::size_t>(n * scale);
  bytes = in_bytes;
  return true;
}

bool is_channel_close_code(std::string_view code) noexcept {
  return code == "done" || code == "refused" || code == "flow" || code == "gone" ||
         code == "limit" || code == "error";
}

value_t channel_closed_error(const char *verb, const channel_end &end) {
  // An end with no reason reads as room-stream-read's does (room_streams.cpp's end_value).
  const std::string reason = end.reason.empty() ? std::string("the stream ended") : end.reason;
  const std::string message = std::string(verb) + ": " + end.code + ": " + reason;
  return exception_from(dsl_error("RuntimeError", message, "builtin",
                                  {{"code", value_t(end.code)}, {"reason", value_t(reason)}}));
}

value_t stdio_refused_error(const char *verb, const std::string &key) {
  const char *which = std::string_view(verb) == "eprint" ? "stderr" : "stdout";
  return exception_from(
      dsl_error("RuntimeError", std::string(verb) + ": its " + which + " ('" + key +
                                    "') is full and refuses more (full: refuse)"));
}

namespace detail {

namespace {
std::size_t payload_length(const value_t &v) noexcept {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return s->size();
  if (const auto *b = std::get_if<bytes_value>(&v.v))
    return b->data.size();
  // Any other value is as long as its CBOR, which is what msg-send puts on the state bus for it
  // (symbols as themselves). One with none (a closure, a host object) counts 0.
  try {
    return encode_cbor(v, cbor_options{/*handles=*/nullptr, /*symbols=*/true}).size();
  } catch (...) {
    return 0;
  }
}
} // namespace

std::size_t message_bytes(const value_t &msg) noexcept {
  if (const auto *d = std::get_if<dict_ptr>(&msg.v)) {
    if (*d)
      for (const auto &[k, v] : **d)
        if (k == "payload")
          return payload_length(v);
    return 0;
  }
  return payload_length(msg);
}

channel_end released_end() { return {"gone", "the channel was released"}; }

std::string copies_refusal(const std::string &key, std::span<const std::string> copies) {
  if (copies.size() > kMaxChannelCopies)
    return "it has " + std::to_string(copies.size()) + " copies (at most " +
           std::to_string(kMaxChannelCopies) + ")";
  for (std::size_t i = 0; i < copies.size(); ++i) {
    const std::string &c = copies[i];
    if (c.empty())
      return "a copy has no key";
    if (c.find('#') != std::string::npos)
      return "the copy " + c + " is a runtime key (it has a '#')";
    if (c == key)
      return "it copies into itself";
    if (std::find(copies.begin(), copies.begin() + static_cast<std::ptrdiff_t>(i), c) !=
        copies.begin() + static_cast<std::ptrdiff_t>(i))
      return "it copies into " + c + " twice";
  }
  return {};
}

std::string send_wait_key(const std::string &key) { return key + "#send"; }

bool is_send_wait_key(std::string_view key) noexcept {
  constexpr std::string_view suffix = "#send";
  return key.size() >= suffix.size() && key.substr(key.size() - suffix.size()) == suffix;
}

bool channel_table::fits(const entry &e, std::size_t count, std::size_t bytes) noexcept {
  if (!e.policy)
    return true;
  if (count == 0)
    return true; // an empty queue takes any one message
  if (e.policy->bytes)
    return e.bytes + bytes <= e.policy->capacity;
  return count < e.policy->capacity;
}

void channel_table::park(const std::string &key, parked p) {
  const auto old = parked_.find(p.pid);
  if (old != parked_.end()) {
    if (entry *e = find(old->second)) {
      const int pid = p.pid;
      e->senders.erase(std::remove_if(e->senders.begin(), e->senders.end(),
                                      [pid](const parked &x) { return x.pid == pid; }),
                       e->senders.end());
    }
  }
  parked_[p.pid] = key;
  p.seq = ++park_seq_;
  get(key).senders.push_back(std::move(p));
}

std::uint64_t channel_table::park_host(const std::string &key, value_t msg, std::size_t bytes,
                                       host_sent_fn done, bool copy) {
  parked p;
  p.copy = copy;
  p.msg = std::move(msg);
  p.bytes = bytes;
  p.seq = ++park_seq_;
  p.host = ++host_ticket_;
  p.done = std::move(done);
  const std::uint64_t ticket = p.host;
  get(key).senders.push_back(std::move(p)); // never in parked_, which a pid finds
  return ticket;
}

std::optional<channel_table::parked> channel_table::take_host(const std::string &key,
                                                              std::uint64_t ticket) {
  if (entry *const e = ticket != 0 ? find(key) : nullptr)
    for (auto it = e->senders.begin(); it != e->senders.end(); ++it)
      if (it->host == ticket) {
        std::optional<parked> taken(std::move(*it));
        e->senders.erase(it);
        return taken;
      }
  return std::nullopt;
}

std::uint64_t channel_table::wait_host(entry &e, host_take_fn take) {
  e.takers.push_back({++host_ticket_, std::move(take)});
  return host_ticket_;
}

bool channel_table::cancel_taker(const std::string &key, std::uint64_t ticket) {
  entry *const e = ticket != 0 ? find(key) : nullptr;
  if (!e || std::erase_if(e->takers, [ticket](const taker &t) { return t.ticket == ticket; }) == 0)
    return false;
  drop_bare(key);
  return true;
}

std::size_t channel_table::give(entry &e, const value_t *msg, const channel_end *end) {
  std::vector<taker> takers;
  takers.swap(e.takers); // each waits for one
  for (const taker &t : takers)
    if (t.take)
      t.take(msg, end);
  return takers.size();
}

bool channel_table::give_one(const std::string &key, const value_t &msg) {
  entry *const e = find(key);
  if (!e || e->takers.empty())
    return false;
  const taker first = std::move(e->takers.front());
  e->takers.erase(e->takers.begin());
  if (first.take)
    first.take(&msg, nullptr);
  drop_bare(key);
  return true;
}

void channel_table::drop_bare(const std::string &key) {
  const entry *const e = find(key);
  if (e && !e->policy && !e->closed && e->senders.empty() && e->takers.empty() && e->pacing.empty())
    erase(key);
}

bool channel_table::reserve(std::string prefix) {
  if (prefix.empty() || std::find(reserved_.begin(), reserved_.end(), prefix) != reserved_.end())
    return false;
  reserved_.push_back(std::move(prefix));
  return true;
}

bool channel_table::reserved_by(std::span<const std::string> prefixes,
                                std::string_view key) noexcept {
  for (const std::string &p : prefixes)
    if (key.size() > p.size() && key.substr(0, p.size()) == p && key[p.size()] >= '0' &&
        key[p.size()] <= '9')
      return true;
  return false;
}

const channel_end *channel_table::end_of(const std::string &key) const noexcept {
  if (const entry *const e = find(key))
    return e->closed ? &e->end : nullptr;
  return reserved(key) ? &reserved_end_ : nullptr;
}

void channel_table::settle(const std::string &key) {
  const entry *const e = reserved_.empty() ? nullptr : find(key);
  if (e && e->closed && e->senders.empty() && e->takers.empty() && e->pacing.empty() &&
      reserved(key))
    map_.erase(key);
}

bool channel_table::any_under(const std::string &root) const {
  if (root.empty())
    return !map_.empty();
  for (const auto &[key, _] : map_)
    if (key.size() >= root.size() && key.compare(0, root.size(), root) == 0 &&
        (key.size() == root.size() || key[root.size()] == '.'))
      return true;
  return false;
}

bool channel_table::any_under(std::span<const std::string> roots) const {
  if (map_.empty())
    return false;
  return std::any_of(roots.begin(), roots.end(),
                     [this](const std::string &r) { return any_under(r); });
}

std::vector<std::pair<std::string, channel_table::entry>>
channel_table::take_under(const std::string &prefix) {
  std::vector<std::pair<std::string, entry>> out;
  for (auto it = map_.begin(); it != map_.end();) {
    if (it->first.compare(0, prefix.size(), prefix) == 0) {
      out.emplace_back(it->first, std::move(it->second));
      it = map_.erase(it);
    } else {
      ++it;
    }
  }
  std::erase_if(reserved_, [&](const std::string &p) { return p.starts_with(prefix); });
  // IO-1b: a primary taken out copies no more.
  if (!copiers_.empty())
    for (const auto &[key, e] : out)
      if (e.policy)
        for (const std::string &c : e.policy->copies)
          if (const auto by = copiers_.find(c); by != copiers_.end()) {
            std::erase(by->second, key);
            if (by->second.empty())
              copiers_.erase(by);
          }
  return out;
}

void channel_table::note_copier(const std::string &copy, const std::string &primary) {
  std::vector<std::string> &by = copiers_[copy];
  if (std::find(by.begin(), by.end(), primary) == by.end())
    by.push_back(primary);
}

const std::vector<std::string> *channel_table::copiers_of(const std::string &copy) const noexcept {
  const auto it = copiers_.find(copy);
  return it == copiers_.end() ? nullptr : &it->second;
}

} // namespace detail
} // namespace cvc::state_exec

// IO-4 (stdio_spec.h): the value a `stdio:` key, or a verb's `stdio` option, gives one name.

#include <algorithm>
#include <cvc/state/state_exec/channel_flow.h>
#include <cvc/state/state_exec/stdio_spec.h>
#include <optional>

namespace cvc::state_exec {

std::string to_string(const stdio_target &t) {
  switch (t.k) {
  case stdio_target::kind::inherit:
    return "inherit";
  case stdio_target::kind::own:
    return "own";
  case stdio_target::kind::null:
    return "null";
  case stdio_target::kind::to:
    return "{to: " + t.channel + "}";
  }
  return "own";
}

namespace {

const char *values_of(stdio_name n) {
  return n == stdio_name::in ? "inherit, own, null or {to: <channel>}"
                             : "inherit, own, null, {to: <channel>} or {tee: [...]}";
}

// The one entry of a {to: ...} or {tee: ...}, or null with `why` set.
const std::pair<std::string, value_t> *only_entry(const std::string &name, stdio_name n,
                                                  const dict_ptr &d, std::string &why) {
  if (!d || d->empty()) {
    why = name + " takes " + values_of(n) + ", got an empty dict";
    return nullptr;
  }
  if (d->size() != 1) {
    why = name + " takes one of {to: <channel>} and {tee: [...]}, not both or more";
    return nullptr;
  }
  return &d->front();
}

// One target: a word, or {to: ch}. `name` is what the message calls the stream.
bool parse_target(const std::string &name, stdio_name n, const value_t &v, stdio_target &out,
                  std::string &why) {
  using kind = stdio_target::kind;
  if (const auto *s = std::get_if<std::string>(&v.v)) {
    if (*s == "inherit")
      out = {kind::inherit, {}};
    else if (*s == "own")
      out = {kind::own, {}};
    else if (*s == "null")
      out = {kind::null, {}};
    else {
      why = name + " takes " + values_of(n) + ", got '" + *s + "'";
      if (!s->empty())
        why += " (for the channel, write {to: " + *s + "})";
      return false;
    }
    return true;
  }
  const auto *d = std::get_if<dict_ptr>(&v.v);
  if (!d) {
    why = name + " takes " + values_of(n) + ", got " + v.type_name();
    return false;
  }
  const auto *e = only_entry(name, n, *d, why);
  if (!e)
    return false;
  if (e->first == "tee") {
    why = name + " takes no tee inside a tee";
    return false;
  }
  if (e->first != "to") {
    why = name + " takes " + values_of(n) + ", not '" + e->first + "'";
    return false;
  }
  const auto *ch = std::get_if<std::string>(&e->second.v);
  if (!ch) {
    why = name + " takes {to: <channel>} with a channel's name, got " + e->second.type_name();
    return false;
  }
  if (ch->empty()) {
    why = name + " takes {to: <channel>}, and the channel's name is empty";
    return false;
  }
  if (ch->find('#') != std::string::npos) {
    why =
        name + " can't go to '" + *ch + "': a name with a '#' is one of the runtime's own channels";
    return false;
  }
  if (is_stdio_name(*ch)) {
    why = name + " can't go to '" + *ch + "' as a channel: inherit is the starter's own " + name;
    return false;
  }
  out = {kind::to, *ch};
  return true;
}

// {tee: [v, c, ...]}.
bool parse_tee(const std::string &name, stdio_name n, const value_t &v, stdio_spec &out,
               std::string &why) {
  const auto *l = std::get_if<list_ptr>(&v.v);
  if (!l) {
    why = name + " takes {tee: [<where it goes>, <a copy>, ...]}, and the tee is no list, but " +
          v.type_name();
    return false;
  }
  const std::size_t size = *l ? (*l)->size() : 0;
  if (size < 2) {
    why = name + "'s tee needs where it goes and at least one copy";
    return false;
  }
  if (size - 1 > kMaxChannelCopies) {
    why = name + "'s tee has " + std::to_string(size - 1) + " copies, and takes at most " +
          std::to_string(kMaxChannelCopies);
    return false;
  }
  if (!parse_target(name, n, (**l)[0], out.primary, why))
    return false;
  for (std::size_t i = 1; i < size; ++i) {
    stdio_target c;
    if (!parse_target(name, n, (**l)[i], c, why))
      return false;
    if (c.k == stdio_target::kind::own || c.k == stdio_target::kind::null) {
      why = name + "'s tee can't copy to " + to_string(c) +
            ": a copy goes to inherit or to {to: <channel>}";
      return false;
    }
    if (c == out.primary ||
        std::find(out.copies.begin(), out.copies.end(), c) != out.copies.end()) {
      why = name + "'s tee names " + to_string(c) + " twice";
      return false;
    }
    out.copies.push_back(std::move(c));
  }
  return true;
}

} // namespace

bool parse_stdio_spec(stdio_name n, const value_t &v, stdio_spec &out, std::string &why) {
  const std::string name = to_string(n);
  stdio_spec spec;
  const auto *d = std::get_if<dict_ptr>(&v.v);
  if (d && *d && (*d)->size() == 1 && (*d)->front().first == "tee") {
    if (n == stdio_name::in) {
      why = name + " takes no tee: a tee copies what a program sends";
      return false;
    }
    if (!parse_tee(name, n, (*d)->front().second, spec, why))
      return false;
  } else if (!parse_target(name, n, v, spec.primary, why)) {
    return false;
  }
  out = std::move(spec);
  return true;
}

} // namespace cvc::state_exec

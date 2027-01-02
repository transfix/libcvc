/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A control scheme's bindings from state, and the input leaves they are matched with (see the
// header).

#include <cstddef>
#include <cvc/ariadne/bind.h> // read_or
#include <cvc/ariadne/control_bindings.h>
#include <cvc/ariadne/keys.h> // split_keys, canonical_key
#include <cvc/core/app.h>
#include <cvc/core/text.h> // read_number
#include <utility>

namespace cvc {
namespace ariadne {

namespace {

// The JSON the input leaves hold, read from the front: names, and numbers whatever the process's
// locale (net/json_lite.h reads a number with the locale's decimal point). A read that fails
// leaves the text where it is or part way, and the caller gives the whole text up.
class leaf_reader {
public:
  explicit leaf_reader(std::string_view text) : _rest(text) {}

  // The next character past the space, taken when it is `c`.
  bool take(char c) {
    space();
    if (_rest.empty() || _rest.front() != c)
      return false;
    _rest.remove_prefix(1);
    return true;
  }
  bool done() {
    space();
    return _rest.empty();
  }
  bool number(double &out) {
    space();
    const std::size_t n = cvc::text::read_number(_rest, out);
    _rest.remove_prefix(n);
    return n > 0;
  }
  // A string, its escapes undone.
  bool name(std::string &out) {
    out.clear();
    if (!take('"'))
      return false;
    while (!_rest.empty()) {
      const char c = _rest.front();
      _rest.remove_prefix(1);
      if (c == '"')
        return true;
      if (c != '\\')
        out += c;
      else if (!escaped(out))
        return false;
    }
    return false;
  }

private:
  void space() {
    while (!_rest.empty() && (_rest.front() == ' ' || _rest.front() == '\t' ||
                              _rest.front() == '\n' || _rest.front() == '\r'))
      _rest.remove_prefix(1);
  }
  // What follows a backslash. Half of a surrogate pair names no key.
  bool escaped(std::string &out) {
    if (_rest.empty())
      return false;
    const char c = _rest.front();
    _rest.remove_prefix(1);
    switch (c) {
    case '"':
    case '\\':
    case '/':
      out += c;
      return true;
    case 'b':
      out += '\b';
      return true;
    case 'f':
      out += '\f';
      return true;
    case 'n':
      out += '\n';
      return true;
    case 'r':
      out += '\r';
      return true;
    case 't':
      out += '\t';
      return true;
    case 'u':
      return code_point(out);
    default:
      return false;
    }
  }
  bool code_point(std::string &out) {
    if (_rest.size() < 4)
      return false;
    unsigned cp = 0;
    for (int i = 0; i < 4; ++i) {
      const char h = _rest[static_cast<std::size_t>(i)];
      cp <<= 4;
      if (h >= '0' && h <= '9')
        cp |= static_cast<unsigned>(h - '0');
      else if (h >= 'a' && h <= 'f')
        cp |= static_cast<unsigned>(h - 'a' + 10);
      else if (h >= 'A' && h <= 'F')
        cp |= static_cast<unsigned>(h - 'A' + 10);
      else
        return false;
    }
    _rest.remove_prefix(4);
    if (cp >= 0xD800 && cp <= 0xDFFF)
      return false;
    if (cp < 0x80) {
      out += static_cast<char>(cp);
    } else if (cp < 0x800) {
      out += static_cast<char>(0xC0 | (cp >> 6));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
      out += static_cast<char>(0xE0 | (cp >> 12));
      out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
      out += static_cast<char>(0x80 | (cp & 0x3F));
    }
    return true;
  }

  std::string_view _rest;
};

} // namespace

void load_bindings(cvc::app &app, const control_scheme &defaults, const binding_paths &at,
                   control_resolver &into) {
  for (const control_action &a : defaults.actions) {
    const std::string keys = read_or<std::string>(app, at.keys + a.id, std::string());
    into.set_keys(a.id, keys.empty() ? a.binding.keys : split_keys(keys));
    const std::string pad = read_or<std::string>(app, at.pad + a.id, std::string());
    into.set_pad(a.id, pad.empty() ? a.binding.pad : split_keys(pad));
  }
}

std::set<std::string> held_keys_of(std::string_view json) {
  std::set<std::string> held;
  leaf_reader in(json);
  if (!in.take('['))
    return {};
  if (!in.take(']')) {
    do {
      std::string name;
      if (!in.name(name))
        return {};
      std::string key = canonical_key(name);
      if (!key.empty())
        held.insert(std::move(key));
    } while (in.take(','));
    if (!in.take(']'))
      return {};
  }
  return in.done() ? held : std::set<std::string>();
}

std::map<std::string, double> pad_inputs_of(std::string_view json) {
  std::map<std::string, double> inputs;
  leaf_reader in(json);
  if (!in.take('{'))
    return {};
  if (!in.take('}')) {
    do {
      std::string name;
      double reading = 0.0;
      if (!in.name(name) || !in.take(':') || !in.number(reading))
        return {};
      inputs[name] = reading;
    } while (in.take(','));
    if (!in.take('}'))
      return {};
  }
  return in.done() ? inputs : std::map<std::string, double>();
}

} // namespace ariadne
} // namespace cvc

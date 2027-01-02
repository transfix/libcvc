/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The exact text real places write (real_place.cpp, real_place_osm.cpp, osm.cpp): JSON strings, and
// numbers from integers, so the same world has the same bytes on every platform.

#ifndef CVC_WORLD_REAL_PLACE_TEXT_H
#define CVC_WORLD_REAL_PLACE_TEXT_H

#include <cstdint>
#include <cstdio>
#include <string>

namespace cvc {
namespace world {

inline std::string json_string(const std::string &v) {
  std::string out = "\"";
  for (const char ch : v) {
    const unsigned char c = static_cast<unsigned char>(ch);
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        char b[8];
        std::snprintf(b, sizeof b, "\\u%04x", c);
        out += b;
      } else {
        out.push_back(ch);
      }
    }
  }
  return out + "\"";
}

// A value in 10^-places units as a decimal: no exponent, no trailing zeros, "-0" as "0".
inline std::string scaled_text(std::int64_t v, int places) {
  const bool neg = v < 0;
  std::uint64_t scale = 1;
  for (int i = 0; i < places; ++i)
    scale *= 10;
  const std::uint64_t a =
      neg ? 0ull - static_cast<std::uint64_t>(v) : static_cast<std::uint64_t>(v);
  std::string s = std::to_string(a / scale);
  if (a % scale != 0) {
    std::string f = std::to_string(a % scale);
    f.insert(0, static_cast<std::size_t>(places) - f.size(), '0');
    while (f.back() == '0')
      f.pop_back();
    s += "." + f;
  }
  return (neg && a != 0 ? "-" : "") + s;
}
// Centimetres as metres.
inline std::string cm_text(std::int64_t cm) { return scaled_text(cm, 2); }

// The start of a reply that is not what was asked for, on one line, for an error.
inline std::string printable_head(const std::string &bytes) {
  std::string head = bytes.substr(0, 200);
  for (char &c : head)
    if (static_cast<unsigned char>(c) < 0x20)
      c = ' ';
  return head;
}

} // namespace world
} // namespace cvc

#endif // CVC_WORLD_REAL_PLACE_TEXT_H

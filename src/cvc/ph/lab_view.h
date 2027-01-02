/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// What the C-PHAST lab's views share (lab_intrinsics.cpp, lab_intrinsics_go2.cpp): numbers as
// text, chart series and markers in the chart widget's layout, and a feasibility verdict in words.

#ifndef __CVC_PH_LAB_VIEW_H__
#define __CVC_PH_LAB_VIEW_H__

#include <cmath>
#include <cstdio>
#include <cvc/ph/query.h>
#include <cvc/state/state_exec/types.h>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ph {
namespace lab_view {

namespace se = state_exec;

inline std::string fmt(double v, const char *f = "%.4g") {
  if (!std::isfinite(v))
    return "—";
  char b[64];
  std::snprintf(b, sizeof b, f, v);
  return b;
}

inline se::value_t text(std::string s) { return se::value_t(std::move(s)); }
inline se::value_t integer(long long v) { return se::value_t(std::int64_t(v)); }

// Comma-separated numbers, as a chart's x, y, lo and hi (an item that is not finite is a gap).
inline std::string csv(const std::vector<double> &v) {
  std::string s;
  char b[32];
  for (size_t i = 0; i < v.size(); ++i) {
    if (i)
      s += ',';
    if (std::isfinite(v[i])) {
      std::snprintf(b, sizeof b, "%.6g", v[i]);
      s += b;
    }
  }
  return s;
}

inline se::value_t series(const std::string &label, const std::vector<double> &x,
                          const std::vector<double> &y, const std::string &style,
                          const std::vector<double> *lo = nullptr,
                          const std::vector<double> *hi = nullptr) {
  std::vector<std::pair<std::string, se::value_t>> e = {
      {"label", text(label)}, {"x", text(csv(x))}, {"y", text(csv(y))}, {"style", text(style)}};
  if (lo && hi) {
    e.push_back({"lo", text(csv(*lo))});
    e.push_back({"hi", text(csv(*hi))});
  }
  return se::make_dict(std::move(e));
}

inline se::value_t chart(std::vector<se::value_t> s, std::vector<se::value_t> markers = {}) {
  return se::make_dict(
      {{"s", se::make_list(std::move(s))}, {"m", se::make_list(std::move(markers))}});
}

inline se::value_t marker(double x, const std::string &label) {
  return se::make_dict(
      {{"x", text(fmt(x, "%.6g"))}, {"label", text(label)}, {"kind", text("note")}});
}

// A table's columns, for a `columns: {bind}` (each a label).
inline se::value_t columns(const std::vector<std::string> &labels) {
  std::vector<se::value_t> c;
  for (const std::string &l : labels)
    c.push_back(se::make_dict({{"label", text(l)}}));
  return se::make_list(std::move(c));
}

inline const char *feasibility_text(feasibility f) {
  switch (f) {
  case feasibility::admitted:
    return "admitted: every limit holds, bounds included";
  case feasibility::rejected:
    return "rejected: a limit breaks, bounds included";
  default:
    return "unresolved: a bound straddles a limit";
  }
}

} // namespace lab_view
} // namespace ph
} // namespace cvc

#endif

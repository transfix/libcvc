/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// VolumeLook -- see inc/cvc/gl/VolumeLook.h.

#include <algorithm>
#include <cvc/gl/VolumeLook.h>

namespace cvc {
namespace gl {

bool VolumeLook::operator==(const VolumeLook &o) const {
  return has_tf == o.has_tf && (!has_tf || tf == o.tf) && has_color == o.has_color &&
         (!has_color || color == o.color) && opacity == o.opacity;
}

void VolumeLook::apply(std::vector<double> &color_table, std::vector<double> &opacity_table,
                       double lo, double hi) const {
  if (has_tf) {
    double a = 0.0, b = 1.0;
    cvc::tf::effective_domain(tf, true, lo, hi, a, b);
    color_table = cvc::tf::color_table(tf, a, b);
    opacity_table = cvc::tf::opacity_table(tf, a, b);
  }
  if (has_color)
    for (std::size_t i = 0; i + 3 < color_table.size(); i += 4)
      for (int c = 0; c < 3; ++c)
        color_table[i + 1 + c] = color[c];
  if (opacity >= 0.0)
    for (std::size_t i = 0; i + 1 < opacity_table.size(); i += 2)
      opacity_table[i + 1] = std::clamp(opacity_table[i + 1] * opacity, 0.0, 1.0);
}

namespace {

// A flat table of `stride` values per point (the value first), sorted by value, sampled
// piecewise-linearly at v (held past its ends); `out` gets the stride - 1 channels, zeros when
// the table is empty.
void sample_table(const std::vector<double> &t, std::size_t stride, double v, double *out) {
  const std::size_t n = t.size() / stride;
  const std::size_t ch = stride - 1;
  if (n == 0) {
    std::fill(out, out + ch, 0.0);
    return;
  }
  if (v <= t[0] || n == 1) {
    std::copy(t.begin() + 1, t.begin() + stride, out);
    return;
  }
  if (v >= t[(n - 1) * stride]) {
    std::copy(t.begin() + (n - 1) * stride + 1, t.begin() + n * stride, out);
    return;
  }
  std::size_t i = 1;
  while (i < n && t[i * stride] < v)
    ++i;
  const double v0 = t[(i - 1) * stride], v1 = t[i * stride];
  const double f = v1 > v0 ? (v - v0) / (v1 - v0) : 1.0;
  for (std::size_t c = 0; c < ch; ++c)
    out[c] = t[(i - 1) * stride + 1 + c] * (1.0 - f) + t[i * stride + 1 + c] * f;
}

// Sort a flat table's points by value, stably.
void sort_table(std::vector<double> &t, std::size_t stride) {
  const std::size_t n = t.size() / stride;
  std::vector<std::size_t> order(n);
  for (std::size_t i = 0; i < n; ++i)
    order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&t, stride](std::size_t a, std::size_t b) {
    return t[a * stride] < t[b * stride];
  });
  std::vector<double> sorted;
  sorted.reserve(n * stride);
  for (const std::size_t i : order)
    sorted.insert(sorted.end(), t.begin() + i * stride, t.begin() + (i + 1) * stride);
  t.swap(sorted);
}

} // namespace

void VolumeLook::apply_coupled(std::vector<double> &value_rgba, double lo, double hi) const {
  if (empty())
    return;
  std::vector<double> color, alpha;
  for (std::size_t i = 0; i + 4 < value_rgba.size(); i += 5) {
    color.insert(color.end(), value_rgba.begin() + i, value_rgba.begin() + i + 4);
    alpha.push_back(value_rgba[i]);
    alpha.push_back(value_rgba[i + 4]);
  }
  apply(color, alpha, lo, hi);
  sort_table(color, 4);
  sort_table(alpha, 2);
  std::vector<double> values;
  for (std::size_t i = 0; i + 3 < color.size(); i += 4)
    values.push_back(color[i]);
  for (std::size_t i = 0; i + 1 < alpha.size(); i += 2)
    values.push_back(alpha[i]);
  std::sort(values.begin(), values.end());
  values.erase(std::unique(values.begin(), values.end()), values.end());
  value_rgba.clear();
  for (const double v : values) {
    double rgb[3], a = 0.0;
    sample_table(color, 4, v, rgb);
    sample_table(alpha, 2, v, &a);
    value_rgba.insert(value_rgba.end(), {v, rgb[0], rgb[1], rgb[2], a});
  }
}

void VolumeLook::restyle(float &r, float &g, float &b, float &a) const {
  if (has_color) {
    r = static_cast<float>(color[0]);
    g = static_cast<float>(color[1]);
    b = static_cast<float>(color[2]);
  }
  if (opacity >= 0.0)
    a = std::clamp(static_cast<float>(a * opacity), 0.0f, 1.0f);
}

} // namespace gl
} // namespace cvc

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// frame_rate.h — the main view's frame rate, as the shell's FPS overlay shows it
// (docs/roadmap/ARIADNE_SHELL.md 4.14, the main window's `fps` leaf; docs/ARIADNE.md §5.31).
//
// Measured on the host's frame clock (Runtime::frame_clock: the steady clock read at the top of
// each render(), which a host calls once for each frame it draws, or the time a host pinned with
// set_frame_clock), never on a document's ticks. Frames are counted over windows of
// kFrameRateWindow seconds, and each window's rate is blended into the shown one with a time
// constant of kFrameRateSmooth seconds, so the number changes a few times a second and does not
// flicker with each frame. Pure: a test drives it with any clock.

#ifndef __CVC_ARIADNE_FRAME_RATE_H__
#define __CVC_ARIADNE_FRAME_RATE_H__

#include <cmath>
#include <cstdio>
#include <string>

namespace cvc {
namespace ariadne {

inline constexpr double kFrameRateWindow = 0.25; // seconds a reading counts frames over
inline constexpr double kFrameRateSmooth = 0.25; // the shown rate's time constant, seconds
inline constexpr double kFrameRateStall = 1.0;   // a window this long is taken as it is

class FrameRateMeter {
public:
  // One frame drawn at `t` seconds on the frame clock. True when a window closed and the shown rate
  // was read again. A clock that goes back (a host pinned an earlier time, or a clock of its own)
  // starts afresh, with no reading until its first window closes; a frame at the same time as the
  // last one (a pinned clock that did not move) counts nothing.
  bool tick(double t) {
    if (!std::isfinite(t) || last_ < 0.0 || t < last_) {
      *this = FrameRateMeter();
      last_ = start_ = std::isfinite(t) && t >= 0.0 ? t : -1.0;
      return false;
    }
    if (t == last_)
      return false;
    last_ = t;
    ++frames_;
    const double span = t - start_;
    if (span < kFrameRateWindow - 1e-6)
      return false;
    const double rate = frames_ / span;
    // The first reading and one after a stall are taken as they are; the rest blended in.
    fps_ = !measured_ || span >= kFrameRateStall
               ? rate
               : fps_ + (rate - fps_) * (span / (span + kFrameRateSmooth));
    measured_ = true;
    start_ = t;
    frames_ = 0;
    return true;
  }
  bool measured() const { return measured_; }
  double fps() const { return measured_ ? fps_ : 0.0; }

private:
  double last_ = -1.0, start_ = -1.0;
  int frames_ = 0;
  double fps_ = 0.0;
  bool measured_ = false;
};

// The number as the mirror (ariadne.main_window.fps) holds it: one decimal, "" before the first
// reading.
inline std::string frame_rate_value(const FrameRateMeter &m) {
  if (!m.measured())
    return std::string();
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.1f", m.fps());
  return buf;
}

// The text the overlay draws: the number right-aligned in five places and "fps" ("  9.5 fps",
// " 60.0 fps"), so in a monospace font its right edge and its digits stay put; "   -- fps" before
// the first reading.
inline std::string frame_rate_text(const FrameRateMeter &m) {
  char buf[48];
  if (m.measured())
    std::snprintf(buf, sizeof buf, "%5.1f fps", m.fps());
  else
    std::snprintf(buf, sizeof buf, "%5s fps", "--");
  return buf;
}

} // namespace ariadne
} // namespace cvc

#endif // __CVC_ARIADNE_FRAME_RATE_H__

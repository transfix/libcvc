/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A chart's time x axis (`x_time:`, Kind::Chart): ticks on a nice step in UTC or the local zone,
// and the texts a readout and a terminal's heading show. Shared by every backend, so ImGui and the
// text chart read the same. Dates are computed here (civil from days), not by strftime, so they
// read the same whatever the locale; only the local zone's offset and name come from the system.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cvc/ariadne/backend.h>
#include <cvc/ariadne/bind.h>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

namespace {

constexpr long long kMinute = 60, kHour = 3600, kDay = 86400, kWeek = 7 * kDay;
// Beyond this a "time" is not one (about 31,000 years either side of 1970): plain numbers.
constexpr double kMaxSeconds = 1e12;
constexpr const char *kMonths[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
constexpr const char *kWeekdays[] = {"Mon", "Tue", "Wed", "Thu", "Fri", "Sat", "Sun"};

long long floor_div(long long a, long long b) {
  return a / b - ((a % b != 0) && ((a < 0) != (b < 0)));
}
long long ceil_div(long long a, long long b) { return -floor_div(-a, b); }

// Days since 1970-01-01 of a proleptic Gregorian date, and back (H. Hinnant's algorithms).
long long days_from_civil(long long y, unsigned m, unsigned d) {
  y -= m <= 2;
  const long long era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = static_cast<unsigned>(y - era * 400);
  const unsigned doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + static_cast<long long>(doe) - 719468;
}

struct Wall {
  long long y = 1970;
  unsigned mo = 1, d = 1; // 1-based
  long long days = 0;     // since 1970-01-01
  long long sec = 0;      // into the day
  int wday = 3;           // 0 Monday .. 6 Sunday
};

// A wall-clock second count (Unix seconds shifted by the zone's offset) as a date and a time.
Wall wall_of(long long w) {
  Wall a;
  a.days = floor_div(w, kDay);
  a.sec = w - a.days * kDay;
  a.wday = static_cast<int>(((a.days + 3) % 7 + 7) % 7); // 1970-01-01 was a Thursday
  long long z = a.days + 719468;
  const long long era = (z >= 0 ? z : z - 146096) / 146097;
  const unsigned doe = static_cast<unsigned>(z - era * 146097);
  const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const unsigned mp = (5 * doy + 2) / 153;
  a.d = doy - (153 * mp + 2) / 5 + 1;
  a.mo = mp < 10 ? mp + 3 : mp - 9;
  a.y = static_cast<long long>(yoe) + era * 400 + (a.mo <= 2);
  return a;
}

bool local_tm(long long t, std::tm &out) {
  const std::time_t tt = static_cast<std::time_t>(t);
#if defined(_WIN32)
  // MSVC's localtime_s takes 1970 to 3000 only, and outside that calls the CRT's invalid-parameter
  // handler (a fail-fast in a release build): no answer, so the time is shown as UTC.
  if (t < 0 || t > 32535215999LL)
    return false;
  return localtime_s(&out, &tt) == 0;
#else
  return localtime_r(&tt, &out) != nullptr;
#endif
}

// The zone's offset from UTC at Unix second t, in seconds (0 for UTC, or where the system has no
// answer).
long long zone_offset(long long t, ChartTime zone) {
  std::tm tm{};
  if (zone != ChartTime::Local || !local_tm(t, tm))
    return 0;
  const long long civil = days_from_civil(tm.tm_year + 1900LL, static_cast<unsigned>(tm.tm_mon + 1),
                                          static_cast<unsigned>(tm.tm_mday)) *
                              kDay +
                          tm.tm_hour * kHour + tm.tm_min * kMinute + tm.tm_sec;
  return civil - t;
}

std::string zone_name(long long t, ChartTime zone) {
  if (zone != ChartTime::Local)
    return "UTC";
  std::tm tm{};
  if (local_tm(t, tm)) {
    char buf[64] = {0};
    if (std::strftime(buf, sizeof buf, "%Z", &tm) > 0) {
      const std::string n = buf;
      // An abbreviation (CST, CEST, UTC, +0530); Windows' long names fall to the offset.
      if (n.size() <= 6 &&
          std::none_of(n.begin(), n.end(), [](unsigned char c) { return std::isspace(c) != 0; }))
        return n;
    }
  }
  const long long off = zone_offset(t, zone);
  if (off == 0)
    return "UTC";
  const long long a = off < 0 ? -off : off;
  char buf[48];
  if (a % kHour == 0)
    std::snprintf(buf, sizeof buf, "UTC%c%02lld", off < 0 ? '-' : '+', a / kHour);
  else
    std::snprintf(buf, sizeof buf, "UTC%c%02lld:%02lld", off < 0 ? '-' : '+', a / kHour,
                  a % kHour / kMinute);
  return buf;
}

std::string two(long long v) {
  char buf[24];
  std::snprintf(buf, sizeof buf, "%02lld", v);
  return buf;
}

std::string clock_text(const Wall &a, bool seconds) {
  std::string s = two(a.sec / kHour) + ":" + two(a.sec % kHour / kMinute);
  if (seconds)
    s += ":" + two(a.sec % kMinute);
  return s;
}
std::string date_text(const Wall &a) { return std::string(kMonths[a.mo - 1]) + " " + two(a.d); }
std::string weekday_text(const Wall &a) { return std::string(kWeekdays[a.wday]) + " " + two(a.d); }

bool in_range(double t) { return std::isfinite(t) && std::fabs(t) < kMaxSeconds; }

std::string plain(double v) {
  char buf[48];
  std::snprintf(buf, sizeof buf, "%.6g", v);
  return buf;
}

} // namespace

std::vector<ChartTick> chart_time_ticks(double lo, double hi, ChartTime zone, int max_ticks) {
  std::vector<ChartTick> out;
  if (zone == ChartTime::None || !(hi > lo) || !in_range(lo) || !in_range(hi))
    return out;
  const double span = hi - lo;
  const double most = std::max(1, max_ticks);
  static constexpr long long kSteps[] = {
      1,       5,           10,           15,           30,
      kMinute, 5 * kMinute, 10 * kMinute, 15 * kMinute, 30 * kMinute,
      kHour,   2 * kHour,   3 * kHour,    6 * kHour,    12 * kHour,
      kDay,    kWeek};
  long long step = 0;
  for (long long s : kSteps)
    if (span / static_cast<double>(s) <= most) {
      step = s;
      break;
    }
  long long months = 0; // a calendar step, past a week
  if (step == 0) {
    for (long long m : {1LL, 2LL, 3LL, 6LL, 12LL})
      if (span / (static_cast<double>(m) * 30.44 * kDay) <= most) {
        months = m;
        break;
      }
    if (months == 0) { // whole years: 1, 2 or 5 times a power of ten
      const double years = span / (365.25 * kDay) / most;
      long long y = 1;
      for (long long mag = 1; static_cast<double>(y) < years && mag < 1000000000LL; mag *= 10)
        for (long long f : {1LL, 2LL, 5LL})
          if (static_cast<double>(y = f * mag) >= years)
            break;
      months = 12 * y;
    }
  }

  // The ticks are laid in wall-clock seconds (the zone's own midnight and hours) and turned back
  // into Unix seconds at each one's own offset, so a daylight-saving change keeps whole hours.
  const long long t0 = static_cast<long long>(std::ceil(lo));
  const long long off0 = zone_offset(t0, zone);
  const auto unix_of = [&](long long w) {
    return static_cast<double>(w - zone_offset(w - off0, zone));
  };
  const auto label = [&](long long w) {
    const Wall a = wall_of(w);
    if (months >= 12)
      return std::to_string(a.y);
    if (months > 0)
      return std::string(kMonths[a.mo - 1]) + " " + std::to_string(a.y);
    if (step < kDay)
      return a.sec == 0 ? date_text(a) : clock_text(a, step < kMinute);
    if (step == kDay && span <= 10.0 * kDay)
      return weekday_text(a);
    return date_text(a);
  };
  const auto take = [&](long long w) {
    const double t = unix_of(w);
    if (t > hi)
      return false;
    if (t >= lo)
      out.push_back({t, label(w)});
    return out.size() < 256;
  };

  const long long wlo = t0 + off0;
  if (months == 0) {
    // A week starts on a Monday (1970-01-05, four days after the epoch); the rest on multiples of
    // the step from the wall's midnight.
    const long long base = step == kWeek ? 4 * kDay : 0;
    for (long long w = base + ceil_div(wlo - base, step) * step;; w += step)
      if (!take(w))
        break;
    return out;
  }
  const Wall a = wall_of(wlo);
  long long idx = a.y * 12 + (a.mo - 1);
  const bool on_first = a.d == 1 && a.sec == 0;
  long long first = ceil_div(idx, months) * months;
  if (first == idx && !on_first)
    first += months;
  for (idx = first;; idx += months) {
    const long long y = floor_div(idx, 12);
    const unsigned m = static_cast<unsigned>(idx - y * 12 + 1);
    if (!take(days_from_civil(y, m, 1) * kDay))
      break;
  }
  return out;
}

std::string chart_time_text(double t, ChartTime zone, double span) {
  if (zone == ChartTime::None || !in_range(t))
    return plain(t);
  const long long s = static_cast<long long>(std::floor(t));
  const Wall a = wall_of(s + zone_offset(s, zone));
  return date_text(a) + " " + clock_text(a, span < 10.0 * kMinute) + " " + zone_name(s, zone);
}

std::string chart_time_range(double lo, double hi, ChartTime zone) {
  if (zone == ChartTime::None || !in_range(lo) || !in_range(hi))
    return plain(lo) + ".." + plain(hi);
  const long long l = static_cast<long long>(std::floor(lo)),
                  h = static_cast<long long>(std::floor(hi));
  const Wall a = wall_of(l + zone_offset(l, zone)), b = wall_of(h + zone_offset(h, zone));
  const bool seconds = hi - lo < 10.0 * kMinute;
  const std::string zn = " " + zone_name(h, zone);
  if (hi - lo > 2.0 * kDay) {
    if (hi - lo <= 180.0 * kDay)
      return date_text(a) + ".." + date_text(b) + zn;
    return date_text(a) + " " + std::to_string(a.y) + ".." + date_text(b) + " " +
           std::to_string(b.y) + zn;
  }
  if (a.days == b.days)
    return clock_text(a, seconds) + ".." + clock_text(b, seconds) + zn;
  return date_text(a) + " " + clock_text(a, seconds) + ".." + date_text(b) + " " +
         clock_text(b, seconds) + zn;
}

ChartTime chart_time_named(const std::string &text) {
  std::string s;
  for (char c : text)
    if (!std::isspace(static_cast<unsigned char>(c)))
      s += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  if (s == "utc")
    return ChartTime::Utc;
  if (s == "local")
    return ChartTime::Local;
  return to_bool_int(s, 0) != 0 ? ChartTime::Utc : ChartTime::None;
}

} // namespace ariadne
} // namespace cvc

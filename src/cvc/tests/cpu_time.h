// This process's CPU time, for the tests that say a wait burns none.
#ifndef CVC_TESTS_CPU_TIME_H
#define CVC_TESTS_CPU_TIME_H

#include <cstdint>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN // no winsock.h, which winsock2.h clashes with
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

namespace cvc_test {

// So far, every thread's, in seconds.
inline double cpu_seconds() {
#if defined(_WIN32)
  FILETIME made, ended, kernel, user;
  GetProcessTimes(GetCurrentProcess(), &made, &ended, &kernel, &user);
  const auto s = [](const FILETIME &t) {
    return ((static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime) / 1e7;
  };
  return s(kernel) + s(user);
#else
  rusage u{};
  getrusage(RUSAGE_SELF, &u);
  const auto s = [](const timeval &t) { return t.tv_sec + t.tv_usec / 1e6; };
  return s(u.ru_utime) + s(u.ru_stime);
#endif
}

} // namespace cvc_test

#endif // CVC_TESTS_CPU_TIME_H

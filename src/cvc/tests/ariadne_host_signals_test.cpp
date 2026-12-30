// IO-3a (docs/roadmap/ARIADNE_STDIO.md 6.5; host_signals.h): what a trap route gives a host on
// Windows, a console's events as signals, and SIGPIPE ignored for a host's whole process. The
// routes themselves, and POSIX's traps, are multi_app_integration_test's.

#include <chrono>
#include <cvc/ariadne/host_signals.h>
#include <cvc/core/app.h>
#include <gtest/gtest.h>
#include <string>
#include <thread>

#ifdef _WIN32
#include "own_console.h"
#else
#include <cerrno>
#include <csignal>
#include <unistd.h>
#endif

namespace {

using cvc::ariadne::signal_number;
using cvc::ariadne::signal_route;
using cvc::ariadne::signals_of;

#ifdef _WIN32
// The next signal `app` is sent, waited for: the system runs a console's handlers on a thread it
// starts for each event.
std::string next_signal(cvc::app &app) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  for (;;) {
    if (std::string s = signals_of(app).take_trapped(); !s.empty())
      return s;
    if (std::chrono::steady_clock::now() > until)
      return "none in 30 s";
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
}

TEST(HostSignals, AConsolesCtrlCAndCtrlBreakAreTrappedAsSigint) {
  RUN_IN_OWN_CONSOLE();
  SetConsoleCtrlHandler(nullptr, FALSE); // a parent may have had Ctrl-C ignored
  cvc::app a;
  signal_route route(a, signal_route::mode::trap);
  ASSERT_TRUE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0));
  EXPECT_EQ(next_signal(a), "SIGINT");
  EXPECT_EQ(signals_of(a).take_trapped(), "") << "each is taken once";
  ASSERT_TRUE(GenerateConsoleCtrlEvent(CTRL_BREAK_EVENT, 0));
  EXPECT_EQ(next_signal(a), "SIGINT");
  EXPECT_FALSE(signals_of(a).stop_requested()) << "a trap route stopped its app";
}

TEST(HostSignals, AConsolesEventsGoToTheRoutedAppOnly) {
  RUN_IN_OWN_CONSOLE();
  SetConsoleCtrlHandler(nullptr, FALSE);
  cvc::app a, b;
  signal_route to_a(a, signal_route::mode::trap);
  {
    signal_route to_b(b, signal_route::mode::trap);
    ASSERT_TRUE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0));
    EXPECT_EQ(next_signal(b), "SIGINT");
    EXPECT_EQ(signals_of(a).take_trapped(), "") << "an event routed to b reached a";
  }
  ASSERT_TRUE(GenerateConsoleCtrlEvent(CTRL_C_EVENT, 0));
  EXPECT_EQ(next_signal(a), "SIGINT") << "the outer route did not come back";
}

TEST(HostSignals, ATrappedSignalsNumberGivesAWindowsHostItsExitCode) {
  EXPECT_EQ(signal_number("SIGINT"), 2);   // 130, as a shell reports it
  EXPECT_EQ(signal_number("SIGTERM"), 15); // 143
  EXPECT_EQ(signal_number("SIGUSR1"), 0);
}
#else
TEST(HostSignals, IgnoredSigpipeLeavesAWriteItsError) {
  struct sigaction before {};
  ASSERT_EQ(sigaction(SIGPIPE, nullptr, &before), 0);
  cvc::ariadne::ignore_sigpipe();
  struct sigaction now {};
  sigaction(SIGPIPE, nullptr, &now);
  EXPECT_EQ(now.sa_handler, SIG_IGN);
  if (now.sa_handler == SIG_IGN) { // else the write below ends the test program
    int fds[2] = {-1, -1};
    ASSERT_EQ(::pipe(fds), 0);
    ::close(fds[0]);
    // From another thread, as a host's writers are, with SIGPIPE in no mask.
    std::thread([&] {
      errno = 0;
      EXPECT_EQ(::write(fds[1], "x", 1), -1);
      EXPECT_EQ(errno, EPIPE);
    }).join();
    ::close(fds[1]);
  }
  sigaction(SIGPIPE, &before, nullptr);
}
#endif

} // namespace

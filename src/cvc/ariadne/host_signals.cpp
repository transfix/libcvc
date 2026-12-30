// OS signals for a host program, sent to one app — see inc/cvc/ariadne/host_signals.h.

#if defined(__wasi__)
// wasip1 delivers no signals to a program: wasi-libc's <signal.h> is an #error without its
// emulation, and the emulation's handlers only ever run from raise(). A route therefore has
// nothing to take; a stop comes from request_stop() alone, and nothing is ever trapped.
#include <cvc/ariadne/host_signals.h>
#include <cvc/core/app.h>

namespace cvc {
namespace ariadne {

std::string host_signals::take_trapped() { return {}; }

host_signals &signals_of(cvc::app &a) { return a.slot<host_signals>(); }

struct signal_route::saved {};

signal_route::signal_route(cvc::app &, mode) : saved_(std::make_unique<saved>()) {}

signal_route::~signal_route() = default;

int signal_number(const std::string &) { return 0; }

void ignore_sigpipe() {}

} // namespace ariadne
} // namespace cvc

#else // !__wasi__

#include <csignal>
#include <cvc/ariadne/host_signals.h>
#include <cvc/core/app.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace cvc {
namespace ariadne {

namespace {

static_assert(std::atomic<host_signals *>::is_always_lock_free &&
                  std::atomic<bool>::is_always_lock_free &&
                  std::atomic<unsigned>::is_always_lock_free,
              "a signal handler may only touch lock-free atomics");

// Where the process's signals go: the routed app's host_signals, or null when no route is up. A
// signal handler can reach only static storage, so this one pointer is the process's, as the
// handlers are; signal_route sets it. The flags it points at are that app's own.
std::atomic<host_signals *> g_raised{nullptr};

// The signals a stop route takes.
constexpr int kStops[] = {SIGINT, SIGTERM};
constexpr int kStopCount = static_cast<int>(sizeof(kStops) / sizeof(kStops[0]));

// The signals a trap route records, in host_signals::trapped_'s bit order.
struct Trap {
  int signo;
  const char *name;
};
#ifndef _WIN32
constexpr Trap kTraps[] = {{SIGTERM, "SIGTERM"}, {SIGHUP, "SIGHUP"},   {SIGINT, "SIGINT"},
                           {SIGQUIT, "SIGQUIT"}, {SIGUSR1, "SIGUSR1"}, {SIGUSR2, "SIGUSR2"}};
constexpr int kTrapCount = static_cast<int>(sizeof(kTraps) / sizeof(kTraps[0]));
constexpr int kMaxRouted = kTrapCount;
static_assert(kStopCount <= kMaxRouted, "a stop route saves its handlers in the same arrays");
#else
// A console's events, as signals.
constexpr Trap kTraps[] = {{SIGTERM, "SIGTERM"}, {SIGINT, "SIGINT"}};
constexpr int kTrapCount = static_cast<int>(sizeof(kTraps) / sizeof(kTraps[0]));
constexpr int kMaxRouted = kStopCount;

// Whether the newest route traps: a console's events are a stop route's std::signal handlers'
// otherwise.
std::atomic<bool> g_trapping{false};
// The console handlers running now, each on a thread the system started: a route that goes waits
// for them, so none touches an app that has gone.
std::atomic<int> g_in_console_handler{0};
#endif

} // namespace

// The handlers' way in to an app's flags. Only lock-free atomics: all a handler may touch.
struct signal_handlers {
  static void stop() noexcept {
    if (host_signals *s = g_raised.load())
      s->stop_.store(true);
  }
  // Record `signo` for the routed app. False with no route up, or when the last one of its kind
  // hasn't been taken yet.
  static bool trap(int signo) noexcept {
    host_signals *s = g_raised.load();
    if (!s)
      return false;
    for (int i = 0; i < kTrapCount; ++i)
      if (kTraps[i].signo == signo)
        return (s->trapped_.fetch_or(1u << i) & (1u << i)) == 0;
    return false;
  }
  static std::string take(host_signals &s) {
    for (int i = 0; i < kTrapCount; ++i) {
      const unsigned bit = 1u << i;
      if (s.trapped_.fetch_and(~bit) & bit)
        return kTraps[i].name;
    }
    return {};
  }
};

namespace {
extern "C" void on_stop_signal(int) { signal_handlers::stop(); }
#ifndef _WIN32
extern "C" void on_trap_signal(int signo) { (void)signal_handlers::trap(signo); }
#else
// A console's control handler. TRUE keeps the event from the handlers before this one, and from
// the default, which ends the process: so an event nobody took the last of is left to it, and a
// second Ctrl-C ends a host that has stopped polling.
BOOL WINAPI on_console_event(DWORD event) {
  const bool interrupt = event == CTRL_C_EVENT || event == CTRL_BREAK_EVENT;
  g_in_console_handler.fetch_add(1);
  const bool taken = g_trapping.load() && signal_handlers::trap(interrupt ? SIGINT : SIGTERM);
  g_in_console_handler.fetch_sub(1);
  if (taken && !interrupt)
    Sleep(INFINITE); // the process ends when this returns: its main has about 5 s to end it first
  return taken ? TRUE : FALSE;
}
#endif
} // namespace

std::string host_signals::take_trapped() { return signal_handlers::take(*this); }

host_signals &signals_of(cvc::app &a) { return a.slot<host_signals>(); }

struct signal_route::saved {
  host_signals *previous = nullptr; // the route this one replaced
  int count = 0;
  int signo[kMaxRouted] = {};
#ifndef _WIN32
  struct sigaction action[kMaxRouted];
#else
  void (*action[kMaxRouted])(int) = {};
  bool trapping = false; // the route before this one trapped
  bool console = false;  // this one's console handler is up
#endif
};

signal_route::signal_route(cvc::app &a, mode m) : saved_(std::make_unique<saved>()) {
  saved &s = *saved_;
  // The route first, then the handlers, so a signal that comes between finds this app.
  s.previous = g_raised.exchange(&signals_of(a));
#ifndef _WIN32
  struct sigaction sa {};
  sigemptyset(&sa.sa_mask);
  const auto take = [&](int signo) {
    if (sigaction(signo, &sa, &s.action[s.count]) == 0)
      s.signo[s.count++] = signo;
  };
  if (m == mode::stop) {
    sa.sa_handler = on_stop_signal;
    sa.sa_flags = SA_RESTART; // as std::signal has it on glibc: a blocking call carries on
    for (int signo : kStops)
      take(signo);
  } else {
    sa.sa_handler = on_trap_signal;
    for (const Trap &t : kTraps)
      take(t.signo);
  }
#else
  // Windows has SIGINT (Ctrl+C) and SIGTERM (raise) to stop on, and a console's events to trap.
  // The CRT puts a handler back to SIG_DFL as it calls it, so a second Ctrl+C ends the process.
  s.trapping = g_trapping.exchange(m == mode::trap);
  if (m == mode::trap)
    s.console = SetConsoleCtrlHandler(on_console_event, TRUE) != FALSE;
  else
    for (int signo : kStops) {
      void (*previous)(int) = std::signal(signo, on_stop_signal);
      if (previous != SIG_ERR) {
        s.action[s.count] = previous;
        s.signo[s.count++] = signo;
      }
    }
#endif
}

signal_route::~signal_route() {
  saved &s = *saved_;
  // The handlers first, then the route, so a signal that comes between still finds an app: this
  // route's, which outlives it.
  for (int i = s.count; i-- > 0;) {
#ifndef _WIN32
    sigaction(s.signo[i], &s.action[i], nullptr);
#else
    std::signal(s.signo[i], s.action[i]);
#endif
  }
#ifdef _WIN32
  if (s.console)
    SetConsoleCtrlHandler(on_console_event, FALSE);
  g_trapping.store(s.trapping);
#endif
  g_raised.store(s.previous);
#ifdef _WIN32
  while (g_in_console_handler.load() != 0) // one that loaded this route's app may still set it
    SwitchToThread();
#endif
}

int signal_number(const std::string &name) {
  for (const Trap &t : kTraps)
    if (name == t.name)
      return t.signo;
  return 0;
}

void ignore_sigpipe() {
#ifdef SIGPIPE
  std::signal(SIGPIPE, SIG_IGN);
#endif
}

} // namespace ariadne
} // namespace cvc

#endif // !__wasi__

// A terminal's dark or light, for `mode: system` (see the header).

#include <chrono>
#include <cstdlib> // std::getenv -- $COLORFGBG
#include <cvc/ariadne/term_appearance.h>
#include <string>

// The same terminals term_graphics.cpp asks: not Windows, the browser or WASI.
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#define CVC_TERM_APPEARANCE_POSIX 1
#include <cstdio>
#include <fcntl.h>
#include <iostream>
#include <poll.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace cvc {
namespace ariadne {

namespace {

int hex_digit(char c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  return -1;
}

// One channel of 1 to 4 hex digits, as XParseColor scales it: its value over 16^n - 1, to 0..255.
bool channel(std::string_view s, std::uint8_t &out) {
  if (s.empty() || s.size() > 4)
    return false;
  unsigned v = 0;
  for (const char c : s) {
    const int d = hex_digit(c);
    if (d < 0)
      return false;
    v = v * 16 + static_cast<unsigned>(d);
  }
  const unsigned max = (1u << (4 * s.size())) - 1;
  out = static_cast<std::uint8_t>((v * 255 + max / 2) / max);
  return true;
}

// The colour an OSC 11 answer's text names: rgb:R/G/B, rgba:R/G/B/A, #rrggbb.
std::optional<UiColor> spec_color(std::string_view s) {
  UiColor c;
  if (s.size() == 7 && s[0] == '#') {
    if (channel(s.substr(1, 2), c.r) && channel(s.substr(3, 2), c.g) &&
        channel(s.substr(5, 2), c.b))
      return c;
    return std::nullopt;
  }
  std::size_t at = 0;
  int want = 0;
  if (s.rfind("rgb:", 0) == 0) {
    at = 4;
    want = 3;
  } else if (s.rfind("rgba:", 0) == 0) {
    at = 5;
    want = 4;
  } else {
    return std::nullopt;
  }
  std::uint8_t ch[4] = {0, 0, 0, 255};
  for (int i = 0; i < want; ++i) {
    const std::size_t slash = s.find('/', at);
    const bool last = i == want - 1;
    if (last != (slash == std::string_view::npos))
      return std::nullopt;
    const std::string_view part = s.substr(at, last ? std::string_view::npos : slash - at);
    if (!channel(part, ch[i]))
      return std::nullopt;
    at = slash + 1;
  }
  c.r = ch[0];
  c.g = ch[1];
  c.b = ch[2];
  return c; // opaque: a terminal's background is what is behind every cell
}

} // namespace

std::string background_query() { return "\x1b]11;?\x1b\\\x1b[c"; }

std::optional<UiColor> parse_osc11_reply(std::string_view r) {
  for (std::size_t i = r.find("\x1b]11;"); i != std::string_view::npos;
       i = r.find("\x1b]11;", i + 1)) {
    const std::size_t start = i + 5;
    std::size_t end = start;
    while (end < r.size() && r[end] != '\x07' && r[end] != '\x1b')
      ++end;
    if (end >= r.size())
      return std::nullopt; // not ended yet
    if (const std::optional<UiColor> c = spec_color(r.substr(start, end - start)))
      return c;
  }
  return std::nullopt;
}

bool background_reply_done(std::string_view r) {
  for (std::size_t i = r.find("\x1b[?"); i != std::string_view::npos; i = r.find("\x1b[?", i + 1)) {
    std::size_t j = i + 3;
    while (j < r.size() && ((r[j] >= '0' && r[j] <= '9') || r[j] == ';'))
      ++j;
    if (j < r.size() && r[j] == 'c')
      return true;
  }
  return false;
}

std::string background_appearance(UiColor bg) {
  bg.a = 255;
  return ui_to_oklab(bg).L < 0.5 ? "dark" : "light";
}

std::string colorfgbg_appearance(std::string_view value) {
  const std::size_t semi = value.rfind(';');
  if (semi == std::string_view::npos)
    return std::string();
  const std::string_view bg = value.substr(semi + 1);
  if (bg.empty() || bg.size() > 2)
    return std::string();
  int v = 0;
  for (const char c : bg) {
    if (c < '0' || c > '9')
      return std::string();
    v = v * 10 + (c - '0');
  }
  if (v > 15)
    return std::string();
  return v <= 6 || v == 8 ? "dark" : "light";
}

std::optional<UiColor> query_background(const TermExchange &term, int timeout_ms) {
  if (!term.write || !term.read || !term.write(background_query()))
    return std::nullopt;
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
  std::string reply;
  while (!background_reply_done(reply)) {
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                          deadline - std::chrono::steady_clock::now())
                          .count();
    if (left <= 0)
      break;
    const std::string got = term.read(static_cast<int>(left));
    if (got.empty())
      break; // nothing came in the time left (or the terminal is gone)
    reply += got;
  }
  return parse_osc11_reply(reply);
}

std::string terminal_system_appearance(int timeout_ms) {
  std::optional<UiColor> bg;
#ifdef CVC_TERM_APPEARANCE_POSIX
  if (isatty(STDIN_FILENO) && isatty(STDOUT_FILENO)) {
    const int fd = ::open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
    struct termios saved {};
    if (fd >= 0 && tcgetattr(fd, &saved) == 0) {
      struct termios raw = saved;
      raw.c_lflag &= ~static_cast<tcflag_t>(ICANON | ECHO);
      raw.c_cc[VMIN] = 0;
      raw.c_cc[VTIME] = 0;
      tcsetattr(fd, TCSANOW, &raw);
      std::cout.flush(); // what the host printed before goes first
      std::fflush(stdout);
      TermExchange term;
      term.write = [fd](const std::string &q) {
        for (std::size_t off = 0; off < q.size();) {
          const ssize_t k = ::write(fd, q.data() + off, q.size() - off);
          if (k <= 0)
            return false;
          off += static_cast<std::size_t>(k);
        }
        return true;
      };
      term.read = [fd](int ms) {
        struct pollfd pfd {
          fd, POLLIN, 0
        };
        if (::poll(&pfd, 1, ms) <= 0)
          return std::string();
        char buf[256];
        const ssize_t k = ::read(fd, buf, sizeof buf);
        return k > 0 ? std::string(buf, static_cast<std::size_t>(k)) : std::string();
      };
      bg = query_background(term, timeout_ms);
      tcsetattr(fd, TCSANOW, &saved);
    }
    if (fd >= 0)
      ::close(fd);
  }
#else
  (void)timeout_ms;
#endif
  if (bg)
    return background_appearance(*bg);
  const char *fgbg = std::getenv("COLORFGBG");
  return fgbg ? colorfgbg_appearance(fgbg) : std::string();
}

} // namespace ariadne
} // namespace cvc

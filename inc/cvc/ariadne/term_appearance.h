#ifndef CVC_ARIADNE_TERM_APPEARANCE_H
#define CVC_ARIADNE_TERM_APPEARANCE_H

// A terminal's dark or light, for `mode: system` in `ari` (docs/roadmap/ARIADNE_THEMES.md 4.4,
// TH4): the terminal's background colour by the OSC 11 query, dark under 0.5 L (OKLab); with no
// answer within 100 ms, $COLORFGBG; else "" (the host cannot tell). Asked once, at the start of a
// run.
//
// Everything here but terminal_system_appearance() is a pure function of its arguments, or of the
// terminal it is handed (TermExchange), so it is testable without one.

#include <cvc/ariadne/ui_theme.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace cvc {
namespace ariadne {

// The query: OSC 11 with `?` (the background colour), then DA1, which every terminal answers, so
// its reply marks the end of the exchange whether the terminal knows OSC 11 or not.
std::string background_query();

// The OSC 11 answer in `reply`, among whatever else it holds: ESC ] 11 ; rgb:R/G/B, ended by ST
// (ESC \) or BEL, each channel 1 to 4 hex digits scaled as XParseColor scales them (so rgb:ff/ff/ff
// and rgb:ffff/ffff/ffff are both white); rgba: with a fourth channel, and #rrggbb, are read too.
// nullopt when `reply` holds none, or one that is not a colour.
std::optional<UiColor> parse_osc11_reply(std::string_view reply);

// Whether `reply` holds the DA1 answer (CSI ? ... c), after which nothing more is coming.
bool background_reply_done(std::string_view reply);

// "dark" when `bg`'s OKLab lightness is under 0.5, else "light".
std::string background_appearance(UiColor bg);

// $COLORFGBG's background, its last field ("15;0", "15;default;0"): "dark" for 0 to 6 and 8,
// "light" for 7 and 9 to 15, "" for anything else (`default`, nothing, a word, a number past 15).
std::string colorfgbg_appearance(std::string_view value);

// A terminal to ask: `write` sends bytes (false when it cannot), `read` returns what arrived within
// `ms` milliseconds ("" when nothing did).
struct TermExchange {
  std::function<bool(const std::string &)> write;
  std::function<std::string(int ms)> read;
};

// Ask `term` for its background: write background_query(), then read until the DA1 reply arrives
// or `timeout_ms` passes. The colour its OSC 11 answer gave, else nullopt.
std::optional<UiColor> query_background(const TermExchange &term, int timeout_ms);

// The controlling terminal's dark or light (POSIX: /dev/tty in raw mode for the exchange, then put
// back, so call it before anything else owns the terminal), else $COLORFGBG's, else "". Where
// there is no terminal to ask (Windows, the browser, WASI), $COLORFGBG's alone.
std::string terminal_system_appearance(int timeout_ms = 100);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_TERM_APPEARANCE_H

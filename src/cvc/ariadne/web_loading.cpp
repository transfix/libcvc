// Ariadne — a browser page's loading screen. See inc/cvc/ariadne/web_loading.h. No EM_ASYNC_JS
// here: every runtime links this (AppRuntime::load reports its steps), async or not.

#include <chrono>
#include <cvc/ariadne/web_loading.h>
#include <cvc/core/app.h>
#include <utility>

#ifdef __EMSCRIPTEN__
#include <emscripten.h>

// clang-format off: a JavaScript body
EM_JS(void, ariadne_tell_page_loading, (const char *text), {
  if (typeof Module !== 'undefined' && typeof Module.ariadneLoading === 'function')
    Module.ariadneLoading(UTF8ToString(text));
});
// clang-format on
#endif

namespace cvc {
namespace ariadne {

namespace {
// How the app's host lets the page draw its loading screen (set_loading_yield), when it last did
// (report_loading), and the loads in progress (loading_scope).
struct loading_draws {
  static constexpr const char *app_slot = "cvc.ariadne.loading_draws";
  std::function<void()> yield;
  std::chrono::steady_clock::time_point last{};
  int loads = 0;
};
} // namespace

loading_scope::loading_scope(cvc::app &app) : app_(app) { ++app_.slot<loading_draws>().loads; }

loading_scope::~loading_scope() { --app_.slot<loading_draws>().loads; }

void set_loading_yield(cvc::app &app, std::function<void()> yield) {
  app.slot<loading_draws>().yield = std::move(yield);
}

void report_loading(cvc::app &app, const std::string &text) {
#ifdef __EMSCRIPTEN__
  loading_draws &d = app.slot<loading_draws>();
  if (d.loads <= 0)
    return;
  ariadne_tell_page_loading(text.c_str());
  if (!d.yield || std::chrono::steady_clock::now() - d.last < std::chrono::milliseconds(250))
    return;
  d.yield();
  d.last = std::chrono::steady_clock::now();
#else
  (void)app;
  (void)text;
#endif
}

} // namespace ariadne
} // namespace cvc

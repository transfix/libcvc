// X11's headers define object-like macros named like ordinary identifiers: <X11/X.h> has `None`
// (0L), `Success`, `Always`, `Complex`, `Convex`, ...; <X11/Xlib.h> adds `Bool`, `Status`, `True`
// and `False`; <X11/Xutil.h> adds `NoValue`, `AllValues`, `ZoomState`, ... A public header that
// declares anything by one of those names stops compiling in a translation unit that includes an
// X11 header first, which a downstream X11 app does. This TU includes the three X11 headers FIRST
// (where X11 is available) and then every public Ariadne header: x11_macro_headers_ariadne.inc,
// which CMake writes from inc/cvc/ariadne at configure time, so a header added later is checked
// too. x11_macro_headers_gl_test.cpp does the same for cvcGL's headers. Platforms without X11
// build it without the macros; where CMake finds X11's headers, x11_macro_headers_required.h stops
// the build unless their macros are still in effect after every libcvc header.
//
// Renamed for this: BorderShow, CanvasPaint::Kind and CanvasHitMode's `None` (now `Off`);
// ChartTime's `None` (`Off`); ArgSpec::Type's `Bool` (`Boolean`); media::Status (`LoadStatus`);
// MainWindowOverride's and PlayPolicy's `Always` (`Allow`); FtxuiBackend's Palette `TrueColor`
// (`Rgb24`); net::E2eeOpened::Status (`OpenStatus`). The words a document or a host writes
// (`none`, `always`, `bool`, ...) did not change.
//
// gtest comes BEFORE X11: googletest itself declares `struct None` (gtest-type-util.h), so
// the macro would break gtest, not just libcvc. This test is about libcvc's headers. The order of
// these includes is the test, so clang-format leaves it alone. cvc/net/e2ee.h is not an Ariadne
// header, but its E2eeOpened::Status was a clash too.
// clang-format off
#include <gtest/gtest.h>

#if __has_include(<X11/X.h>)
#include <X11/X.h>
#endif
#if __has_include(<X11/Xlib.h>)
#include <X11/Xlib.h>
#endif
#if __has_include(<X11/Xutil.h>)
#include <X11/Xutil.h>
#endif

#include "x11_macro_headers_ariadne.inc"
#include <cvc/net/e2ee.h>

#include "x11_macro_headers_required.h"
// clang-format on

#include <cstdio>

namespace {
#ifdef None
static_assert(None == 0L, "X11's None macro is in effect for this translation unit");
constexpr const char *kXh = "in effect";
#else
constexpr const char *kXh = "absent";
#endif
#if defined(Bool) && defined(Status)
static_assert(sizeof(Bool) == sizeof(int), "Xlib's Bool macro is in effect");
constexpr const char *kXlib = "in effect";
#else
constexpr const char *kXlib = "absent";
#endif
#ifdef AllValues
constexpr const char *kXutil = "in effect";
#else
constexpr const char *kXutil = "absent";
#endif
} // namespace

// The log says which of X11's headers this build had: on Linux, all three.
TEST(X11MacroHeaders, SaysWhichX11HeadersItSaw) {
  std::printf("x11_macro_headers_test: <X11/X.h> %s, <X11/Xlib.h> %s, <X11/Xutil.h> %s\n", kXh,
              kXlib, kXutil);
  SUCCEED();
}

TEST(X11MacroHeaders, BorderShowDefaultsToOff) {
  cvc::ariadne::Layout layout;
  EXPECT_EQ(layout.borders, cvc::ariadne::BorderShow::Off);
}

TEST(X11MacroHeaders, CanvasPaintDefaultsToOff) {
  cvc::ariadne::CanvasPaint paint;
  EXPECT_EQ(paint.kind, cvc::ariadne::CanvasPaint::Kind::Off);
  cvc::ariadne::CanvasShape shape;
  EXPECT_EQ(shape.hit, cvc::ariadne::CanvasHitMode::Auto);
  EXPECT_NE(shape.hit, cvc::ariadne::CanvasHitMode::Off);
}

// The renamed enumerators keep the words documents and hosts write.
TEST(X11MacroHeaders, RenamedValuesKeepTheirWords) {
  namespace ar = cvc::ariadne;
  ar::ChartSpec chart;
  EXPECT_EQ(chart.x_time, ar::ChartTime::Off);
  EXPECT_EQ(ar::chart_time_named("none"), ar::ChartTime::Off);

  EXPECT_STREQ(ar::arg_type_name(ar::ArgSpec::Type::Boolean), "bool");

  ar::MainWindowOverride ov = ar::MainWindowOverride::Ask;
  ASSERT_TRUE(ar::parse_main_window_override("always", ov));
  EXPECT_EQ(ov, ar::MainWindowOverride::Allow);
  EXPECT_STREQ(ar::main_window_override_name(ar::MainWindowOverride::Allow), "always");

  ar::media::PlayPolicy policy = ar::media::PlayPolicy::Auto;
  ASSERT_TRUE(ar::media::parse_play_policy("always", policy));
  EXPECT_EQ(policy, ar::media::PlayPolicy::Allow);

  ar::media::ImageView view;
  EXPECT_EQ(view.status, ar::media::LoadStatus::Loading);
  EXPECT_STREQ(ar::media::status_name(ar::media::LoadStatus::Ready), "ready");

  cvc::net::E2eeOpened opened;
  EXPECT_EQ(opened.status, cvc::net::E2eeOpened::OpenStatus::failed);
  EXPECT_STREQ(cvc::net::to_string(cvc::net::E2eeOpened::OpenStatus::no_session), "no-session");

  EXPECT_EQ(ar::FtxuiBackend::Options{}.palette, ar::FtxuiBackend::Options::Palette::Auto);
  EXPECT_NE(ar::FtxuiBackend::Options::Palette::Rgb24, ar::FtxuiBackend::Options::Palette::Auto);
}

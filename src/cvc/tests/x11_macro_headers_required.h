// Included last by both x11_macro_headers TUs, after every libcvc header. Where CMake found an
// X11 header (Linux, and emscripten's sysroot), it defines CVC_X11_REQUIRE_<HEADER>, and the macros
// that header defines must still be in effect here. Otherwise the test would pass without checking
// anything: a build whose include path lost X11, or a header that #undef's one of its macros.
#pragma once

#if defined(CVC_X11_REQUIRE_X_H) && !defined(None)
#error "CMake found <X11/X.h>, but None is not in effect: the include path lost it, or #undef"
#endif
#if defined(CVC_X11_REQUIRE_XLIB_H) && !(defined(Bool) && defined(Status))
#error "CMake found <X11/Xlib.h>, but Bool or Status is not in effect: lost, or #undef"
#endif
#if defined(CVC_X11_REQUIRE_XUTIL_H) && !defined(AllValues)
#error "CMake found <X11/Xutil.h>, but AllValues is not in effect: lost, or #undef"
#endif

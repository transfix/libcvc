// cvcGL's half of x11_macro_headers_test (built with CVC_BUILD_CVCGL): every public cvcGL header
// after X11's headers, so a cvc/gl header that names something X11 defines as a macro (`None`,
// `Status`, `Always`, ...) fails to compile here. x11_macro_headers_test.cpp has the list.
//
// The order is the one a cvcGL app on Linux gets from VTK's X11 render window, which includes
// <X11/Xlib.h> after VTK's own headers: gtest (which declares `struct None`), then the VTK headers
// the cvc/gl headers include (x11_macro_headers_gl_vtk.inc), then X11, then every cvc/gl header
// (x11_macro_headers_gl.inc). X11 before VTK breaks VTK's own vtksys/Status.hxx on `Success`,
// which is VTK's to fix, not libcvc's. CMake writes both lists from inc/cvc/gl at configure time.
// The order of these includes is the test, so clang-format leaves it alone.
// clang-format off
#include <gtest/gtest.h>

#include "x11_macro_headers_gl_vtk.inc"

#if __has_include(<X11/X.h>)
#include <X11/X.h>
#endif
#if __has_include(<X11/Xlib.h>)
#include <X11/Xlib.h>
#endif
#if __has_include(<X11/Xutil.h>)
#include <X11/Xutil.h>
#endif

#include "x11_macro_headers_gl.inc"

#include "x11_macro_headers_required.h"
// clang-format on

TEST(X11MacroHeaders, CvcGlHeadersParseAfterX11) {
#ifdef None
  static_assert(None == 0L, "X11's None macro is in effect for this translation unit");
#endif
  // Switch's "no child" constant used to be named `None`.
  static_assert(cvc::gl::Switch::Off == -1, "Switch::Off traverses no child");
  static_assert(cvc::gl::Switch::All == -3, "Switch::All traverses every child");
  SUCCEED();
}

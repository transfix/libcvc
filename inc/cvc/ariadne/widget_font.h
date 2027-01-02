#ifndef CVC_ARIADNE_WIDGET_FONT_H
#define CVC_ARIADNE_WIDGET_FONT_H

#include <cvc/ariadne/extent.h> // Extent: the font's size
#include <string>

namespace cvc {
namespace ariadne {

// ARIADNE_SPEC.md 10.2 `font:` the font a widget and everything inside it are drawn in, and a
// tooltip's `font:` (TooltipOptions::font). Each field left unset keeps the font around it (the UI
// font at the top).
struct WidgetFont {
  std::string family; // "ui", "mono" or an installed family's name; "" the surrounding one
  Extent size;        // Px: px at UI size 100 %; Percent: of the surrounding size; Auto: kept
  int weight = 0;     // 100 to 900, bold from 600; 0 kept
  int italic = -1;    // 1 italic, 0 upright; -1 kept
  bool any() const { return !family.empty() || size.is_set() || weight != 0 || italic >= 0; }
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_WIDGET_FONT_H

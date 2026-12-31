#ifndef CVC_ARIADNE_TOOLTIP_OPTIONS_H
#define CVC_ARIADNE_TOOLTIP_OPTIONS_H
// §10.2 a tooltip's options: `tooltip:` written as a map, with `text:` and how the tooltip looks
// (its size, font, colours, padding and a picture above the text). What the document wrote is a
// TooltipSpec on the widget; each frame the Runtime resolves it into TooltipOptions (colours from
// their keys and expressions, the picture published) for Backend::set_tooltip_styled.
#include <cvc/ariadne/color_value.h> // ItemColor
#include <string>

namespace cvc {
namespace ariadne {

// One of a tooltip's sizes: px at UI size 100%, or a percent of the screen's width or height.
// Not set while `value` is 0.
struct TooltipExtent {
  float value = 0.0f;
  bool percent = false;
  bool set() const { return value > 0.0f; }
  // In px, on a screen `screen` px across on this axis (in the same px as the result).
  float px(float screen) const { return percent ? screen * value / 100.0f : value; }
  bool operator==(const TooltipExtent &o) const { return value == o.value && percent == o.percent; }
};

// How a backend draws one tooltip. Every field left at its default is the theme's look (the
// tooltip's fill the `raised` role, its text `text`, its border `border`, its padding the
// `window_padding` metric, its font `ui`), as a tooltip with no options is drawn.
struct TooltipOptions {
  TooltipExtent width, height;         // that wide / that tall
  TooltipExtent max_width, max_height; // no wider / no taller
  std::string font_family;             // "" the UI's (drawn once fonts load at run time, TH7)
  float font_size = 0.0f;              // px, 0 the UI's
  int font_weight = 0;                 // 100 to 900, 0 the UI's (TH7, as the family)
  ItemColor color;                     // the text's
  ItemColor background;                // the fill
  ItemColor border;                    // the border's colour
  bool no_border = false;              // `border: none`
  float pad_x = -1.0f, pad_y = -1.0f;  // px between the border and the content, < 0 the theme's
  // The picture above the text: a published image's name (Backend::set_image), "" none. Its
  // pixels are `image_scale` to a px: 1 for a host's picture, the display's scale for one by URI
  // (fitted at it, media::raster_scale). It is drawn no larger than that.
  std::string image;
  double image_scale = 1.0;

  // Whether any option is set: false, and the tooltip is drawn as one with no options.
  bool any() const {
    return width.set() || height.set() || max_width.set() || max_height.set() ||
           !font_family.empty() || font_size > 0.0f || font_weight > 0 || color.set ||
           background.set || border.set || no_border || pad_x >= 0.0f || pad_y >= 0.0f ||
           !image.empty();
  }
};

// What a document wrote for a tooltip as a map, beyond its `text:` (Widget::tooltip): the options
// it wrote (`look`), and what is read each frame. A colour from a key or an expression (as §10.2
// `color:`'s { bind: } and "(...)"), and the picture's source as `image:` and `background:` name
// one (src:, bind:, auth:, status:).
struct TooltipSpec {
  TooltipOptions look;
  std::string color_src, background_src, border_src;
  std::string image_src, image_bind, image_auth, image_status;
  // Whether the map set anything beyond `text:`.
  bool any() const {
    return look.any() || !color_src.empty() || !background_src.empty() || !border_src.empty() ||
           !image_src.empty() || !image_bind.empty();
  }
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_TOOLTIP_OPTIONS_H

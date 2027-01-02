// Fuzz a UI theme document (fuzz_harness.h; docs/roadmap/ARIADNE_THEMES.md 10): its text through
// the YAML parser and read_ui_theme's caps, its bases among the built-in themes, then the look
// resolved in both modes, its contrast at every depth and its terminal colours. A theme is read
// from an installed file or a package, never run, so the reader is the first native code its
// bytes meet.

#include "fuzz_harness.h"

#include <cvc/ariadne/ui_theme.h>
#include <cvc/ariadne/uri.h>
#include <cvc/core/app.h>
#include <fstream>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

using namespace cvc::ariadne;

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  if (size > (1u << 18) + 1024)
    return 0;   // past the 256 KiB cap by more than a little: the cap's own test covers that
  cvc::app app; // an app of its own each time: no state outlives an input (and no singleton)
  register_cvc_uri_handler(app, {CVC_FUZZ_ARIADNE_DIR});
  const std::string text(reinterpret_cast<const char *>(data), size);
  const UiThemeLookup builtins = [](const std::string &id) -> std::optional<UiThemeSource> {
    if (!is_builtin_ui_theme(id))
      return std::nullopt;
    return UiThemeSource{"cvc://themes/" + id + ".ari", true};
  };
  const UiThemeRead r =
      resolve_ui_theme_bases(app, read_ui_theme_text(app, text, "fuzz"), builtins);
  for (UiMode mode : {UiMode::dark, UiMode::light, UiMode::system}) {
    UiOverrides o;
    o.colors[UiRole::text] = UiColor{0x20, 0x20, 0x20, 0xff};
    const UiLook look = resolve_ui_look(r.theme, mode, o, UiHostFacts{});
    for (TermDepth d : {TermDepth::truecolor, TermDepth::c256, TermDepth::c16, TermDepth::mono})
      (void)check_ui_contrast(look, d, true);
    (void)ui_term_pair(look, UiRole::link, UiRole::code, TermDepth::c16);
  }
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  std::vector<std::string> seeds;
  for (const char *id : {"default", "high_contrast", "slate", "sand"}) {
    std::ifstream in(std::string(CVC_FUZZ_ARIADNE_DIR) + "/themes/" + id + ".ari",
                     std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    if (!ss.str().empty())
      seeds.push_back(ss.str());
  }
  seeds.push_back(R"ari(meta: { name: Mine, min_libcvc: 4.0.0 }
theme:
  base: slate
  metrics: { window_rounding: 40, window_padding: [8, 99] }
  fonts: { ui: { family: X, size: 1, files: { regular: ../x.ttf } } }
  variants:
    dark:
      colors: { accent: "#e07a5f", sparkle: "#00000000", text: "(rgb 1 0 0)" }
      main_window: { show: image, image: { src: media/a.png, fit: centre },
                     gradient: { colors: ["#000000", { color: "#ffffff", at: 2 }] } }
      terminal: { ansi: { link: bright_cyan, code: "237", text: "300" }, frame: heavy }
      canvas: { ink: "#ffffff", paper: "#00000080" }
)ari");
  seeds.push_back(R"ari(x-a: &a [1, 1, 1, 1]
x-b: &b [*a, *a, *a, *a]
meta: { name: Loop }
theme: { base: default, variants: { light: { colors: { background: !clew "x" } } } }
)ari");
  seeds.push_back("theme: { variants: { dark: { colors: { background: \"#000\", surface: "
                  "\"#111111\", text: \"#fff\", accent: \"#4296fa\" } } } }\n");
  return seeds;
}

// The overlay's fonts (ImGuiOverlay::loadUiFonts) on a bare ImGui context (no GL): the UI font,
// DejaVu Sans Mono's symbols under it, and, where ImGui has 32-bit characters and draws with
// FreeType (the cvcpkg imgui 1.92.9+cvc.4), Twemoji's emoji in colour. The fonts come from
// <build>/share/libcvc/fonts, beside the program, as an install's come from its share/. Then the
// UI font's faces (§5.20, ImGuiOverlay::uiFontFace), found beside it by their family's names: the
// bundled font copied under such names, so each face is a font of its own. Then the monospace
// font (ImGuiOverlay::monoFont), an installed family by its name (familyFont), and a widget's font
// scope (ARIADNE_SPEC.md 10.2, ImGuiBackend::begin_font) over them.
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>
#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#include <imgui_internal.h> // ImFontBaked, ImFontGlyph
#endif

namespace {

int failures = 0;

void chk(bool ok, const std::string &what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok)
    ++failures;
}

#ifdef CVC_ENABLE_IMGUI
namespace fs = std::filesystem;

// The faces the overlay finds for a UI font `regular`, copied with `faces` beside it into a
// folder of its own (the bundled DejaVu Sans Mono under each name): uiFontFace(1..3) on a context
// that loaded it, as found (true) or not.
std::vector<bool> faces_found(const std::string &dir_name, const std::string &regular,
                              const std::vector<std::string> &faces) {
  const fs::path src = fs::path(CVC_UI_FONTS_SRC) / "DejaVuSansMono.ttf";
  const fs::path dir = fs::temp_directory_path() / dir_name;
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  fs::copy_file(src, dir / regular);
  for (const std::string &f : faces)
    fs::copy_file(src, dir / f);
  ImGuiContext *ctx = ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  cvc::app app;
  cvc::gl::ImGuiOverlay::setUiFontPath(app, (dir / regular).string());
  cvc::gl::ImGuiOverlay::setUiFontFallbacks(app, false);
  cvc::gl::ImGuiOverlay::loadUiFonts(app, io);
  std::vector<bool> found;
  ImFont *main = io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr;
  for (unsigned style = 1; style <= 3; ++style) {
    ImFont *f = cvc::gl::ImGuiOverlay::uiFontFace(io, style);
    found.push_back(f != nullptr && f != main);
  }
  chk(cvc::gl::ImGuiOverlay::uiFontFace(io, 0) == nullptr, "the regular face is the UI font");
  ImGui::DestroyContext(ctx);
  fs::remove_all(dir, ec);
  return found;
}

// This process's environment variable `name`, read again each time the overlay looks for fonts.
void set_env(const char *name, const std::string &value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

// The monospace font (setMonoFontPath) with its faces beside it; an installed family by its name
// (familyFont, from the font directories: CVC_UI_FONT_DIR here), loaded on first use; and the
// font scopes a widget's `font:` opens (ImGuiBackend::begin_font): its family, weight, style and
// size over what is inside them, each unset field the surrounding scope's; and the faces a canvas's
// runs take in them. Copies of the bundled font under each name, so each face is a font of its own.
void mono_families_and_scopes() {
  const fs::path src = fs::path(CVC_UI_FONTS_SRC) / "DejaVuSansMono.ttf";
  const fs::path dir = fs::temp_directory_path() / "cvcgl_fonts_families";
  std::error_code ec;
  fs::remove_all(dir, ec);
  fs::create_directories(dir);
  for (const char *name :
       {"MonoTest-Regular.ttf", "MonoTest-Bold.ttf", "FamTest-Regular.ttf", "FamTest-Italic.ttf"})
    fs::copy_file(src, dir / name);
  set_env("CVC_UI_FONT_DIR", dir.string());
  ImGuiContext *ctx = ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  cvc::app app;
  cvc::gl::ImGuiOverlay::setUiFontPath(app, src.string());
  cvc::gl::ImGuiOverlay::setMonoFontPath(app, (dir / "MonoTest-Regular.ttf").string());
  cvc::gl::ImGuiOverlay::setUiFontFallbacks(app, false);
  cvc::gl::ImGuiOverlay::loadUiFonts(app, io);
  ImFont *ui = io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr;
  ImFont *mono = cvc::gl::ImGuiOverlay::monoFont(io, 0);
  ImFont *mono_bold = cvc::gl::ImGuiOverlay::monoFont(io, 1);
  chk(mono != nullptr && mono != ui, "the monospace font is a font of its own");
  chk(mono_bold != nullptr && mono_bold != mono, "... with its bold face, beside it");
  chk(cvc::gl::ImGuiOverlay::monoFont(io, 2) == nullptr, "... and no italic face without a file");
  ImFont *fam = cvc::gl::ImGuiOverlay::familyFont(io, "Fam Test", 0);
  ImFont *fam_italic = cvc::gl::ImGuiOverlay::familyFont(io, "FamTest", 2);
  chk(fam != nullptr, "an installed family by its name: loaded on first use");
  chk(cvc::gl::ImGuiOverlay::familyFont(io, "famtest", 0) == fam,
      "... once, whatever its name's case and spaces");
  chk(fam_italic != nullptr && fam_italic != fam, "... with its italic face");
  chk(cvc::gl::ImGuiOverlay::familyFont(io, "FamTest", 1) == nullptr, "... and no bold face");
  chk(cvc::gl::ImGuiOverlay::familyFont(io, "No Such Family", 0) == nullptr,
      "a family no font directory has: none");

  // The scopes, drawn by cvcGL's ImGui (its own copy where imgui is static): this context.
  cvc::gl::ImGuiBackend::setImGuiContext(ctx);
  ImGui::GetStyle().FontSizeBase = 16.0f;
  ImGui::NewFrame();
  ImGui::Begin("Fonts");
  cvc::gl::ImGuiBackend be;
  namespace ari = cvc::ariadne;
  const auto close_to = [](float a, float b) { return std::fabs(a - b) < 0.5f; };
  ari::WidgetFont f_mono, f_big, f_bold, f_half, f_fam, f_none;
  f_mono.family = "mono";
  f_big.size = ari::Extent{ari::Unit::Px, 24.0f};
  f_bold.weight = 700;
  f_half.size = ari::Extent{ari::Unit::Percent, 50.0f};
  f_fam.family = "FamTest";
  f_fam.italic = 1;
  f_none.family = "No Such Family";
  f_none.weight = 700;
  be.begin_font(f_mono);
  chk(ImGui::GetFont() == mono, "font: mono draws in the monospace font");
  be.begin_font(f_big);
  chk(ImGui::GetFont() == mono && close_to(ImGui::GetFontSize(), 24.0f),
      "a size inside it keeps its family (24 px)");
  be.begin_font(f_bold);
  chk(ImGui::GetFont() == mono_bold && close_to(ImGui::GetFontSize(), 24.0f),
      "weight: bold is the family's bold face, at the size around it");
  be.begin_font(f_half);
  chk(ImGui::GetFont() == mono_bold && close_to(ImGui::GetFontSize(), 12.0f),
      "a percent is of the surrounding size (12 px)");
  be.end_font();
  be.end_font();
  be.end_font();
  be.end_font();
  chk(ImGui::GetFont() == ui && close_to(ImGui::GetFontSize(), 16.0f),
      "each end_font restores the font around it");
  be.begin_font(f_fam);
  chk(ImGui::GetFont() == fam_italic, "an installed family's italic face");
  be.end_font();
  be.begin_font(f_none);
  chk(ImGui::GetFont() == ui, "a family no directory has keeps the surrounding font");
  be.end_font();
  // A canvas measures each run in the face rich_text draws it in: code in the monospace
  // font, a scope's bold and italic in its family's own. A face is asked for a glyph no other text
  // here has, so its glyphs tell which font measured it.
  constexpr unsigned kItalic = ari::text_style::italic, kCode = ari::text_style::code;
  const auto has = [](ImFont *f, char c) {
    return f->GetFontBaked(16.0f)->IsGlyphLoaded(static_cast<ImWchar>(c));
  };
  be.measure_styled_text("Q", 16.0f, kCode);
  chk(has(mono, 'Q') && !has(ui, 'Q'), "a canvas's code run is in the monospace font");
  be.measure_styled_text("Z", 16.0f, 0u);
  chk(has(ui, 'Z') && !has(mono, 'Z'), "... and its plain text in the UI font");
  f_fam.italic = -1;
  be.begin_font(f_fam);
  be.measure_styled_text("J", 16.0f, kItalic);
  chk(has(fam_italic, 'J') && !has(fam, 'J'), "a family's italic run is in its own italic face");
  be.end_font();
  f_none.weight = 0;
  be.begin_font(f_mono);
  be.begin_font(f_none);
  chk(ImGui::GetFont() == mono, "a family no directory has keeps the family around it");
  be.measure_styled_text("X", 16.0f, ari::text_style::bold);
  chk(has(mono_bold, 'X') && !has(mono, 'X'), "... and that family's bold face");
  be.end_font();
  be.end_font();
  ImGui::End();
  ImGui::EndFrame();
  ImGui::DestroyContext(ctx);
  set_env("CVC_UI_FONT_DIR", "");
  fs::remove_all(dir, ec);
}
#endif

} // namespace

int main() {
#ifndef CVC_ENABLE_IMGUI
  std::printf("SKIP cvcGL was built without CVC_ENABLE_IMGUI\n");
  return 0;
#else
  ImGuiContext *ctx = ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.IniFilename = nullptr;
  io.DisplaySize = ImVec2(800.0f, 600.0f);
  // As the overlay's renderer does: the atlas grows its textures as glyphs are baked, and the
  // fonts are sized when drawn (the overlay adds them at size 0). No GL: nothing uploads them.
  io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
  cvc::app app; // the default UI font settings: an app no one has set any on
  cvc::gl::ImGuiOverlay::loadUiFonts(app, io);
  ImGui::GetStyle().FontSizeBase = 16.0f;
  ImGui::NewFrame();
  ImFont *font = io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr;
  chk(font != nullptr, "the overlay loaded a UI font");
  if (!font)
    return 1;

  // A feed's counts (↩ ⇄ ♥): arrows and symbols most UI fonts lack, from DejaVu Sans Mono.
  chk(font->IsGlyphInFont(0x21A9), "U+21A9 (leftwards arrow with hook) has a glyph");
  chk(font->IsGlyphInFont(0x21C4), "U+21C4 (right arrow over left arrow) has a glyph");
  chk(font->IsGlyphInFont(0x2665), "U+2665 (black heart suit) has a glyph");

#if defined(CVC_IMGUI_FREETYPE)
  if (sizeof(ImWchar) >= 4) {
    const ImWchar hundred = static_cast<ImWchar>(0x1F4AF);
    chk(font->IsGlyphInFont(hundred), "U+1F4AF (hundred points) has a glyph: Twemoji's");
    ImFontBaked *baked = font->GetFontBaked(32.0f);
    const ImFontGlyph *g = baked ? baked->FindGlyph(hundred) : nullptr;
    chk(g != nullptr && g->Codepoint == hundred, "... which bakes at 32 px");
    chk(g != nullptr && g->Colored, "... in colour (FreeType, COLR)");
  } else {
    std::printf("SKIP emoji: this imgui's ImWchar is 16-bit (cvcpkg imgui before 1.92.9+cvc.4)\n");
  }
#else
  std::printf("SKIP emoji: cvcGL draws with stb_truetype (no FreeType loader in this imgui)\n");
#endif

  ImGui::EndFrame();
  ImGui::DestroyContext(ctx);

  // A family as Liberation and Noto name its files: Regular, Bold, Italic (no BoldItalic).
  const std::vector<bool> lib = faces_found("cvcgl_faces_lib", "FaceTest-Regular.ttf",
                                            {"FaceTest-Bold.ttf", "FaceTest-Italic.ttf"});
  chk(lib == std::vector<bool>({true, true, false}),
      "Family-Regular's Bold and Italic are faces, its missing BoldItalic is not");
  // As DejaVu does: Family.ttf, Family-Oblique, Family-BoldOblique.
  const std::vector<bool> dv = faces_found("cvcgl_faces_dejavu", "FaceTest.ttf",
                                           {"FaceTest-Oblique.ttf", "FaceTest-BoldOblique.ttf"});
  chk(dv == std::vector<bool>({false, true, true}), "Family's Oblique and BoldOblique are faces");
  // As Windows does: arial.ttf, arialbd.ttf, ariali.ttf, arialbi.ttf.
  const std::vector<bool> win = faces_found("cvcgl_faces_windows", "arial.ttf", {"arialbi.ttf"});
  chk(win == std::vector<bool>({false, false, true}), "arial's arialbi is its bold italic face");

  mono_families_and_scopes();

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}

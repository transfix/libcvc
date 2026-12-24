// The overlay's fonts (ImGuiOverlay::loadUiFonts) on a bare ImGui context (no GL): the UI font,
// DejaVu Sans Mono's symbols under it, and, where ImGui has 32-bit characters and draws with
// FreeType (the cvcpkg imgui 1.92.9+cvc.4), Twemoji's emoji in colour. The fonts come from
// <build>/share/libcvc/fonts, beside the program, as an install's come from its share/. Then the
// UI font's faces (§5.20, ImGuiOverlay::uiFontFace), found beside it by their family's names: the
// bundled font copied under such names, so each face is a font of its own.
#include <cstdio>
#include <cvc/core/app.h>
#include <cvc/gl/ImGuiOverlay.h>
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

  std::printf("%s\n", failures ? "FAILED" : "PASSED");
  return failures ? 1 : 0;
#endif
}

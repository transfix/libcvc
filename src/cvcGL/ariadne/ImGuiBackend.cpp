// ImGuiBackend — the reference Ariadne backend (see the header). Renders a
// cvc::ariadne Widget tree as Dear ImGui over cvcGL's VTK canvas.
//
// Structure and discrete widgets go through the cvc::gl::ui:: pointer-free subset
// (which already degrades to no-ops without CVC_ENABLE_IMGUI). The two things ui::
// does not expose in value-in/edit-out form — the commit-on-release slider (a
// per-widget edit cache + the IsItemDeactivatedAfterEdit edge) and the value-form
// combo (BeginCombo) — touch raw ImGui directly, guarded by CVC_ENABLE_IMGUI with
// inert stubs otherwise. A drag edits a cache every frame, reports `changed` on
// each frame the value moves and `committed` on release; the core writes each
// change, or only the release for a `commit: release` slider.

#include <algorithm> // std::max
#include <cfloat>
#include <climits>
#include <cmath> // fmod: the arc's turn
#include <cstring>
#include <cvc/ariadne/appearance.h>
#include <cvc/ariadne/ariadne.h>
#include <cvc/ariadne/rich_text.h> // §5.20 layout_rich_text
#include <cvc/core/text.h>         // §5.20 the characters a face lacks
#include <cvc/gl/Clipboard.h>      // set_clipboard
#include <cvc/gl/ImGuiBinding.h>   // cvc::gl::ui::*
#include <cvc/gl/ImGuiOverlay.h>
#include <cvc/gl/TouchScroll.h> // keepTouchDrag: a widget with on_drag: keeps its drag
#include <cvc/gl/ariadne/ImGuiBackend.h>
#include <cvc/gl/ariadne/ui_theme_imgui.h>
#include <memory>
#include <mutex> // §10.8 a file dialog's answer, from SDL's thread
#include <set>
#include <string>
#include <string_view> // for_each_drawable
#include <vector>
#if defined(CVC_ENABLE_SDL) && !defined(__EMSCRIPTEN__)
#include <SDL3/SDL.h> // §10.8 SDL_ShowOpenFileDialog
#define CVC_IMGUI_FILE_DIALOG 1
#endif

#ifdef CVC_ENABLE_IMGUI
#define IMGUI_DEFINE_MATH_OPERATORS // must precede imgui.h (imgui_internal asserts it)
#include "imgui_tooltip.h"          // tooltips that wrap to fit the viewport

#include <cstdint>
#include <imgui.h>
#include <imgui_internal.h> // ImHashStr: a stable per-key slot in the window's storage
#include <vtk_glad.h>       // GL texture entry points (the loader ImGuiOverlay uses)
#endif

namespace cvc {
namespace gl {

// NOTE: no `namespace ui = cvc::gl::ui;` alias — we are already inside `cvc::gl`, so `ui::`
// resolves to the nested `cvc::gl::ui` namespace directly. Aliasing a name that already names
// a namespace in the same scope is a redefinition that Clang rejects (macOS CI), though GCC
// tolerates it. `ariadne` below IS a real alias: there is no `cvc::gl::ariadne` in this TU.
namespace ariadne = cvc::ariadne;

#ifdef CVC_ENABLE_IMGUI
namespace {
// Per-key edit cache for continuous widgets, held in ImGui's current-window
// storage (so it lives and dies with the window, and the same key in two windows
// keeps two independent caches). While the widget is NOT active it follows the
// incoming value, so an external write (script / config / replicated peer) moves
// the slider; while active it holds the in-progress edit. Salted so a key can
// never collide with one of ImGui's own storage keys. Mirrors cvc::gl::ui.
constexpr ImGuiID kCacheSalt = 0x63766367; // 'cvcg'

// §5.32 the window under a modal one that dims the rest of the view (next_window_modal).
constexpr const char *kModalShade = "##ariadne.modal_shade";

constexpr float kFlowGap = 10.0f;   // between flowing windows, and from the viewport's edges
constexpr float kFitFloor = 120.0f; // a fitting window's smallest limit, however near the edge

// A document's px at the UI's size. ImGuiOverlay scales the whole UI by the UI size and the
// display's pixel ratio (style.FontScaleMain x FontScaleDpi), so a window's size:, a column's
// width or a picture's scales with it: a 360 px window holds the same widgets at any UI size and on
// a phone's dense screen. What the core persists (§11.4 geometry, tracks, columns) is in the same
// logical px, so it holds through a change of UI size too.
float ui_px(float v) {
  const ImGuiStyle &s = ImGui::GetStyle();
  return v * s.FontScaleMain * s.FontScaleDpi;
}

// §5.20 a rich text's characters as `face` draws them, with no shaping engine
// (cvc::text::for_each_drawable, which canvas_imgui.cpp's texts use too).
template <class Emit> void for_each_drawable(ImFont *face, std::string_view t, Emit &&emit) {
  cvc::text::for_each_drawable(
      t,
      [face](char32_t cp) {
        return cp <= IM_UNICODE_CODEPOINT_MAX && face->IsGlyphInFont(static_cast<ImWchar>(cp));
      },
      emit);
}

// A phone's view: under 500 CSS px on its short side, either way up (today's phones are 360-430; a
// tablet or a laptop's window is well over). CSS px are the display's pixels over its pixel ratio.
constexpr float kPhoneView = 500.0f;

bool phone_view() {
  const ImVec2 d = ImGui::GetIO().DisplaySize;
  const float css = ImMin(d.x, d.y) / ImMax(ImGui::GetStyle().FontScaleDpi, 0.01f);
  return css > 1.0f && css < kPhoneView;
}

float *cache_float(const char *key, float seed, bool active) {
  ImGuiStorage *store = ImGui::GetStateStorage();
  const ImGuiID id = ImHashStr(key, 0, kCacheSalt);
  float *slot = store->GetFloatRef(id, seed);
  if (!active)
    *slot = seed;
  return slot;
}
int *cache_int(const char *key, int seed, bool active) {
  ImGuiStorage *store = ImGui::GetStateStorage();
  const ImGuiID id = ImHashStr(key, 0, kCacheSalt);
  int *slot = store->GetIntRef(id, seed);
  if (!active)
    *slot = seed;
  return slot;
}

// §5.28 what a field's context menu asked of it, done once the field has the focus again, in its
// own callback, so ImGui's undo has it: Cut deletes [a, b) (the whole text when it is empty), Paste
// puts `text` there, Select all selects it all, Focus only puts the cursor back at b, Set takes
// `text` and selects [a, b) (what the browser's own menu did to the page's editor,
// clipboard::Field). A Paste in a browser waits for the clipboard's answer first (`ticket`), since
// `waiting` (ImGui's time).
struct FieldAction {
  enum class Op { None, Focus, Cut, Paste, SelectAll, Set };
  Op op = Op::None;
  ImGuiID field = 0; // the field's id
  int a = 0, b = 0;
  std::string text;
  int ticket = 0;
  double waiting = -1.0;
  int frames = 0; // frames waited for the field to take the focus, which ends at kFocusFrames
  bool asked = false;
};
constexpr int kFocusFrames = 30;
// A browser's read answers once the user has answered the browser: Firefox and Safari show their
// own Paste button at the pointer each time, which must be clicked too, and Chrome asks once for
// the permission. Past kAskHint s without an answer the field says so; past kReadGiveUp s the
// Paste is given up (its answer, should it come, pastes nothing).
constexpr double kAskHint = 0.3, kReadGiveUp = 60.0;

// TEXT without its line breaks (a one-line field's paste), or with CR LF as LF (a multi-line
// field's).
std::string paste_text(const std::string &text, bool one_line) {
  std::string out;
  out.reserve(text.size());
  for (const char c : text)
    if (c != '\r' && (c != '\n' || !one_line))
      out += c;
  return out;
}

// InputText writing straight into a std::string — what imgui_stdlib's std::string overload does,
// inlined so this TU need not depend on that optional vendored file. CallbackResize grows the
// string to fit as the user types; the buffer handed to ImGui is the string's own storage. With
// `act` (and CallbackAlways), the field does its context menu's action while it is active.
struct InputTextStr {
  std::string *str;
  FieldAction *act = nullptr;
  bool one_line = true;
};
int input_text_resize(ImGuiInputTextCallbackData *data) {
  InputTextStr &u = *static_cast<InputTextStr *>(data->UserData);
  if (data->EventFlag == ImGuiInputTextFlags_CallbackResize) {
    std::string *s = u.str;
    s->resize(static_cast<std::size_t>(data->BufTextLen));
    data->Buf = s->data();
  } else if (data->EventFlag == ImGuiInputTextFlags_CallbackAlways && u.act &&
             u.act->op != FieldAction::Op::None) {
    FieldAction &f = *u.act;
    if (f.op == FieldAction::Op::Set) {
      const std::string t = paste_text(f.text, u.one_line);
      data->DeleteChars(0, data->BufTextLen);
      data->InsertChars(0, t.c_str(), t.c_str() + t.size());
      int a = ImClamp(f.a, 0, data->BufTextLen), b = ImClamp(f.b, 0, data->BufTextLen);
      if (a > b)
        std::swap(a, b);
      data->SelectionStart = a;
      data->SelectionEnd = data->CursorPos = b;
      f.op = FieldAction::Op::None;
      return 0;
    }
    const int len = data->BufTextLen;
    int a = ImClamp(f.a, 0, len), b = ImClamp(f.b, 0, len);
    if (a > b)
      std::swap(a, b);
    switch (f.op) {
    case FieldAction::Op::Cut:
      if (a == b) {
        a = 0;
        b = len;
      }
      data->DeleteChars(a, b - a);
      data->CursorPos = a;
      break;
    case FieldAction::Op::Paste: {
      const std::string t = paste_text(f.text, u.one_line);
      if (b > a)
        data->DeleteChars(a, b - a);
      data->InsertChars(a, t.c_str(), t.c_str() + t.size());
      data->CursorPos = ImMin(a + static_cast<int>(t.size()), data->BufTextLen);
      break;
    }
    case FieldAction::Op::SelectAll:
      data->CursorPos = len;
      break;
    default:
      data->CursorPos = b;
      break;
    }
    data->SelectionStart = f.op == FieldAction::Op::SelectAll ? 0 : data->CursorPos;
    data->SelectionEnd = data->CursorPos;
    f.op = FieldAction::Op::None;
  }
  return 0;
}

// Resolve a §3.0.3b track to pixels: px verbatim, percent as a fraction of the
// parent extent, auto -> 0 (fit / default).
float resolve_track(const ariadne::Track &t, float parent) {
  if (t.unit == ariadne::Unit::Px)
    return ui_px(t.value);
  if (t.unit == ariadne::Unit::Percent)
    return parent * t.value / 100.0f;
  return 0.0f;
}

// A horizontal drag seam between two stacked panes (the classic ImGui splitter
// idiom, §3.0.3b "rows are a manual splitter"): dragging adjusts *a and *b.
bool row_splitter(float thickness, float *a, float *b, float min_a, float min_b, float long_axis) {
  ImGuiContext &g = *GImGui;
  ImGuiWindow *win = g.CurrentWindow;
  const ImGuiID id = win->GetID("##cvcg.rowsplit");
  ImRect bb;
  bb.Min = win->DC.CursorPos;
  bb.Max = ImVec2(bb.Min.x + long_axis, bb.Min.y + thickness);
  return ImGui::SplitterBehavior(bb, id, ImGuiAxis_Y, a, b, min_a, min_b, 0.0f);
}

// §5.9 whether a press on window W's body moves it, as ImGui decides at the end of its frame
// (UpdateMouseMovingWindowEndFrame): a window with no title bar, or one whose body moves it
// (ImGuiWindowBgClickFlags_Move: cvc::gl::ui::DragWindowAnywhere, `drag_anywhere:`), unless it may
// not move at all.
bool body_moves_window(const ImGuiWindow *w) {
  const ImGuiWindow *root = w->RootWindow ? w->RootWindow : w;
  if ((w->Flags & ImGuiWindowFlags_NoMove) || (root->Flags & ImGuiWindowFlags_NoMove))
    return false;
  return (w->BgClickFlags & ImGuiWindowBgClickFlags_Move) ||
         (root->Flags & ImGuiWindowFlags_NoTitleBar);
}

// §5.28 a part of a text selected in place, as on a web page: a drag over a text, a rich text or a
// text view selects from where it was pressed to where the pointer is; a double click selects a
// word, a triple click all of it, and Shift with a click moves the selection's end. Ctrl+C (Cmd+C
// on a Mac) copies it, as does Copy in the text's context menu, and Ctrl+A after a click in a text
// selects all of it. A press anywhere else clears it. One at a time, held by its item's id: the
// text's place among the texts drawn under the same id stack this frame, as its context menu's.
//
// A drag selects only where nothing else takes the press: not a link, a button or a clickable group
// around the text, which take it first (ImGui's hovered or active item), not a window whose body
// moves it (body_moves_window), and not a finger, whose drag scrolls (TouchScroll) and whose long
// press opens the menu. The text draws as it always did; the selection's highlight goes under it,
// in a channel of its own (ImDrawListSplitter), only for the item that has one, so a frame with no
// selection draws what it always drew.
struct TextSelection {
  // Where one row of a text's bytes [b, e) is drawn: from x0, on [y0, y1). A picture (w >= 0) is
  // all or nothing, w wide; text is measured in `font` at `size`.
  struct Seg {
    std::size_t b = 0, e = 0;
    float x0 = 0.0f, y0 = 0.0f, y1 = 0.0f;
    float w = -1.0f;
    ImFont *font = nullptr;
    float size = 0.0f;
  };
  // An item's text and its rows, in order.
  struct Layout {
    const char *text = nullptr;
    std::vector<Seg> segs;

    // The bytes [b, e) of `text` drawn from AT as ImGui's TextUnformatted draws them in the current
    // font: a row per line, wrapped at WRAP px (<= 0: not), rows LH apart.
    void add_text(std::size_t b, std::size_t e, ImVec2 at, float wrap, float lh) {
      ImFont *font = ImGui::GetFont();
      const float size = ImGui::GetFontSize();
      const char *s = text + b, *end = text + e;
      for (float y = at.y;; y += lh) {
        const char *next = end;
        if (s < end)
          ImFontCalcTextSizeEx(font, size, FLT_MAX, wrap, s, end, end, &next, nullptr,
                               ImDrawTextFlags_StopOnNewLine);
        // The row's own bytes: less its line break, and the blanks a wrap skips after it.
        const char *shown = next;
        if (shown > s && shown[-1] == '\n')
          --shown;
        while (shown > s && (shown[-1] == '\r' || ImCharIsBlankA(shown[-1])))
          --shown;
        Seg g;
        g.b = static_cast<std::size_t>(s - text);
        g.e = static_cast<std::size_t>(shown - text);
        g.x0 = at.x;
        g.y0 = y;
        g.y1 = y + lh;
        g.font = font;
        g.size = size;
        segs.push_back(g);
        if (next >= end || next <= s) {
          if (next > s && next[-1] == '\n') { // a last line break: an empty row after it
            g.b = g.e = e;
            g.y0 = y + lh;
            g.y1 = y + 2.0f * lh;
            segs.push_back(g);
          }
          return;
        }
        s = next;
      }
    }
    // A picture drawn at AT, W wide, standing for bytes [b, e) (its :shortcode:).
    void add_picture(std::size_t b, std::size_t e, ImVec2 at, float w, float lh) {
      Seg g;
      g.b = b;
      g.e = e;
      g.x0 = at.x;
      g.y0 = at.y;
      g.y1 = at.y + lh;
      g.w = w;
      segs.push_back(g);
    }

    float width(const Seg &g, std::size_t from, std::size_t to) const {
      if (to <= from)
        return 0.0f;
      if (g.w >= 0.0f)
        return g.w;
      return g.font->CalcTextSizeA(g.size, FLT_MAX, 0.0f, text + from, text + to).x;
    }
    float x_at(const Seg &g, std::size_t k) const { return g.x0 + width(g, g.b, k); }
    bool row_ends(std::size_t i) const {
      return i + 1 >= segs.size() || segs[i + 1].y0 != segs[i].y0;
    }

    // The byte boundary nearest the pointer P: on the row under it (the first row above it before
    // the text, the last after it), the boundary nearest its x.
    std::size_t hit(ImVec2 p) const {
      if (segs.empty())
        return 0;
      if (p.y < segs.front().y0)
        return segs.front().b;
      std::size_t i = 0;
      while (i < segs.size() && p.y >= segs[i].y1)
        ++i;
      if (i == segs.size())
        return segs.back().e;
      for (const float row = segs[i].y0; i < segs.size() && segs[i].y0 == row; ++i) {
        const Seg &g = segs[i];
        if (p.x < g.x0)
          return g.b;
        if (g.w >= 0.0f) {
          if (p.x < g.x0 + g.w)
            return p.x < g.x0 + 0.5f * g.w ? g.b : g.e;
          if (!row_ends(i))
            continue;
          return g.e;
        }
        float x = g.x0;
        for (const char *c = text + g.b, *end = text + g.e; c < end;) {
          unsigned int ch = static_cast<unsigned int>(*c);
          const int n = ch < 0x80 ? 1 : ImTextCharFromUtf8(&ch, c, end);
          const float adv = g.font->CalcTextSizeA(g.size, FLT_MAX, 0.0f, c, c + n).x;
          if (p.x < x + 0.5f * adv)
            return static_cast<std::size_t>(c - text);
          x += adv;
          c += n;
        }
        if (row_ends(i) || p.x < x)
          return g.e;
      }
      return segs.back().e;
    }

    // The selection [lo, hi)'s highlight, in COL: over each row's selected bytes, and a space's
    // width past a row whose line break (or the blank a wrap skipped) is selected too.
    void highlight(ImDrawList *dl, std::size_t lo, std::size_t hi, ImU32 col) const {
      for (std::size_t i = 0; i < segs.size(); ++i) {
        const Seg &g = segs[i];
        if (hi < g.b || lo > g.e)
          continue;
        const std::size_t a = ImMax(lo, g.b), z = ImMin(hi, g.e);
        const bool past = hi > g.e && row_ends(i) && i + 1 < segs.size();
        if (z <= a && !past)
          continue;
        float x1 = x_at(g, a), x2 = x_at(g, z);
        if (past)
          x2 += g.font ? g.font->CalcTextSizeA(g.size, FLT_MAX, 0.0f, " ").x : 0.0f;
        dl->AddRectFilled(ImVec2(x1, g.y0), ImVec2(x2, g.y1), col);
      }
    }
  };

  // One text being drawn: its id, and while it holds the selection, its draw list split in two
  // (the text in channel 1, the highlight under it in channel 0). `want`: its layout may be asked
  // for (it holds the selection, or the mouse was pressed this frame), so a caller with a layout to
  // gather (a line of runs) gathers it.
  struct Item {
    ImGuiID id = 0;
    bool want = false;
    ImDrawList *dl = nullptr;
    std::unique_ptr<ImDrawListSplitter> split;
  };

  // The selection: its item (0: none) and that item's window, its two ends in bytes of the item's
  // text (anchor where it began, caret where the pointer took it), whether a drag is moving the
  // caret, and as of the item's last draw, its text's size and the selected text.
  ImGuiID item = 0;
  ImGuiWindow *window = nullptr;
  std::size_t anchor = 0, caret = 0, size = 0;
  bool dragging = false;
  std::string chosen;
  int drawn = -1;

  // This frame's text under the pointer where a press would select, its window, its size and, on a
  // press, the boundary under the pointer and the word around it.
  ImGuiID under = 0;
  ImGuiWindow *under_win = nullptr;
  std::size_t under_size = 0, under_at = 0, word_b = 0, word_e = 0;

  // The texts drawn this frame, per id-stack key: each one's place among them. `ended`: the id
  // end_item last saw, until the next text begins (part_of_last).
  int frame = -1;
  std::unordered_map<ImGuiID, int> seen;
  ImGuiID ended = 0;

  bool has() const { return item != 0 && anchor != caret; }
  std::size_t lo() const { return ImMin(anchor, caret); }
  std::size_t hi() const { return ImMax(anchor, caret); }
  void clear() {
    item = 0;
    window = nullptr;
    anchor = caret = size = 0;
    dragging = false;
    chosen.clear();
  }

  Item begin_item() {
    if (frame != ImGui::GetFrameCount()) {
      frame = ImGui::GetFrameCount();
      seen.clear();
    }
    const ImGuiID key = ImGui::GetID("##cvc.sel");
    const int nth = seen[key]++;
    Item it;
    it.id = ImHashData(&nth, sizeof nth, key);
    ended = 0;
    const ImGuiIO &io = ImGui::GetIO();
    it.want = it.id == item || (ImGui::IsMouseClicked(ImGuiMouseButton_Left) &&
                                io.MouseSource != ImGuiMouseSource_TouchScreen);
    if (it.id == item) {
      it.dl = ImGui::GetWindowDrawList();
      it.split = std::make_unique<ImDrawListSplitter>();
      it.split->Split(it.dl, 2);
      it.split->SetCurrentChannel(it.dl, 1);
    }
    return it;
  }

  // After the text of IT is drawn, over BB, showing TEXT (N bytes): LAY(Layout &) gives its rows
  // when they are needed.
  template <class Lay>
  void end_item(Item &it, const ImRect &bb, const char *text, std::size_t n, Lay &&lay) {
    ImGuiContext &g = *GImGui;
    ImGuiWindow *win = g.CurrentWindow;
    const ImGuiIO &io = g.IO;
    ended = it.id;
    Layout L;
    L.text = text;
    bool laid = false;
    const auto layout = [&]() -> const Layout & {
      if (!laid)
        lay(L);
      laid = true;
      return L;
    };
    if (!win->SkipItems && io.MouseSource != ImGuiMouseSource_TouchScreen &&
        !body_moves_window(win) && ImGui::IsWindowHovered() &&
        ImGui::IsMouseHoveringRect(bb.Min, bb.Max)) {
      under = it.id;
      under_win = win;
      under_size = n;
      if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        under_at = layout().hit(io.MousePos);
        word(text, n, under_at);
      }
    }
    if (it.id != item)
      return;
    window = win;
    drawn = ImGui::GetFrameCount();
    size = n;
    if (dragging) {
      if (g.ActiveId == item && io.MouseDown[ImGuiMouseButton_Left]) {
        ImGui::KeepAliveID(item);
        caret = layout().hit(io.MousePos);
      } else {
        dragging = false;
        if (g.ActiveId == item)
          ImGui::ClearActiveID();
      }
    }
    anchor = ImMin(anchor, n);
    caret = ImMin(caret, n);
    if (has()) {
      chosen.assign(text + lo(), hi() - lo());
      if (it.split && !win->SkipItems) {
        it.split->SetCurrentChannel(it.dl, 0);
        layout().highlight(it.dl, lo(), hi(), ImGui::GetColorU32(ImGuiCol_TextSelectedBg));
      }
    } else {
      chosen.clear();
    }
    if (it.split)
      it.split->Merge(it.dl);
    it.split.reset();
  }

  // What the text end_item just finished has selected, for its context menu's Copy: null when it
  // has nothing selected, or another text began since.
  const std::string *part_of_last() const {
    return ended != 0 && ended == item && has() ? &chosen : nullptr;
  }

  // The word around byte AT of TEXT (N bytes): letters, digits, '_' and every non-ASCII byte; a
  // byte of anything else is a word of its own.
  void word(const char *text, std::size_t n, std::size_t at) {
    const auto in_word = [&](std::size_t i) {
      const unsigned char c = static_cast<unsigned char>(text[i]);
      return c >= 0x80 || c == '_' || (c >= '0' && c <= '9') ||
             ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');
    };
    word_b = word_e = ImMin(at, n);
    if (word_b < n && !in_word(word_b)) {
      word_e = word_b + 1;
      while (word_e < n && (static_cast<unsigned char>(text[word_e]) & 0xC0) == 0x80)
        ++word_e; // the rest of its UTF-8 sequence
      return;
    }
    while (word_b > 0 && in_word(word_b - 1))
      --word_b;
    while (word_e < n && in_word(word_e))
      ++word_e;
  }

  // At the end of the frame, after every text and before ImGui ends the frame (where a press on a
  // window's body would focus it, or move it): a press on a text no item took begins a selection;
  // any other press clears it. The keys, and the I-beam over a text a press would select.
  void end_frame() {
    ImGuiContext &g = *GImGui;
    const ImGuiIO &io = g.IO;
    if (dragging && g.ActiveId != item)
      dragging = false; // its item is gone, and ImGui let its drag go
    const bool recent = item != 0 && drawn >= ImGui::GetFrameCount() - 1;
    if (recent && (g.ActiveId == 0 || g.ActiveId == item) && !io.WantTextInput) {
      if (has() && ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_C))
        ImGui::SetClipboardText(chosen.c_str());
      if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_A)) {
        anchor = 0;
        caret = size;
      }
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
      if (under != 0 && g.ActiveId == 0 && g.HoveredId == 0 && g.HoveredWindow == under_win) {
        const bool extend = io.KeyShift && under == item;
        if (under != item)
          chosen.clear();
        item = under;
        window = under_win;
        size = under_size;
        drawn = ImGui::GetFrameCount();
        const int clicks = io.MouseClickedCount[ImGuiMouseButton_Left];
        if (extend) {
          caret = under_at;
        } else if (clicks == 2) {
          anchor = word_b;
          caret = word_e;
        } else if (clicks >= 3) {
          anchor = 0;
          caret = under_size;
        } else {
          anchor = caret = under_at;
        }
        dragging = true;
        ImGui::SetActiveID(item, window); // the press is the text's: ImGui doesn't move the window
        ImGui::FocusWindow(window);       // ... and it comes to the front, as a click on it does
      } else {
        clear();
      }
    }
    if (under != 0 && g.HoveredId == 0 && (g.ActiveId == 0 || g.ActiveId == item))
      ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    else if (dragging && g.ActiveId == item)
      ImGui::SetMouseCursor(ImGuiMouseCursor_TextInput);
    under = 0;
    under_win = nullptr;
  }
};
} // namespace
#endif

#ifdef CVC_ENABLE_IMGUI
// A text view's layout and scroll, per key.
struct ImGuiBackend::TextViewState {
  std::string text;                                       // what the layout is of
  std::vector<std::pair<std::size_t, std::size_t>> lines; // each line's [begin, end) in text
  std::vector<float> tops;                                // each line's top; back() = the total
  float wrap_w = -2.0f;                                   // the layout's wrap width (<0: none)
  float scroll = 0.0f;
  bool at_bottom = true;
  // Where the view is being taken (FLT_MAX: the bottom; < 0: nowhere), asked of ImGui each frame
  // until the scroll gets there: ImGui clamps a scroll to the content it measured the frame
  // before, so a text that just grew needs a frame or two. Starts at the bottom.
  float target = FLT_MAX;
  int target_frames = 0;
  bool armed = true;     // reaching the top reports it (re-armed once it leaves the top)
  bool reported = false; // a view whose text fits has reported the room above it
  double fired_at = -1.0;
  float below = 0.0f; // what the window drew after the view last frame
  float end_y = 0.0f; // the window's cursor right after the view

  // Split the text into lines and measure each, wrapped at WRAP_W (<0: one row each).
  void layout(float wrap) {
    wrap_w = wrap;
    lines.clear();
    tops.assign(1, 0.0f);
    const float lh = ImGui::GetTextLineHeightWithSpacing();
    const float gap = lh - ImGui::GetTextLineHeight();
    for (std::size_t i = 0; i <= text.size();) {
      const std::size_t j = std::min(text.find('\n', i), text.size());
      if (j == text.size() && i == j && !lines.empty())
        break; // the text's last newline ends the last line
      lines.emplace_back(i, j);
      float h = lh;
      if (wrap > 0.0f && j > i)
        h = ImGui::CalcTextSize(text.data() + i, text.data() + j, false, wrap).y + gap;
      tops.push_back(tops.back() + h);
      i = j + 1;
    }
  }
};

// §5.28 the context menus. One is open at a time, and what it offers is taken when it opens, so an
// item that changes under it (a log that grows, a field written from outside) leaves it as it was.
// The item it opened on begins its popup, at that item's own popup depth (a bell's entry: inside
// the bell's menu), under an id of its own: a field's comes from the field's id; a text's, from its
// place among the texts under the same id stack this frame, as a rich text's links are.
struct ImGuiBackend::ContextMenus {
  // Document: a document's context_menu: (§5.30) over something with no menu of its own, which
  // offers only the items the core adds.
  enum class Kind { Text, Field, TextView, Selection, Save, Document };
  static constexpr float kLongPress = 0.5f; // s a finger stays still for a menu

  // §5.30 the document's context_menu: areas open in the walk (begin_context_area), innermost
  // last, by ImGui id; and the one whose items join the open menu, under a separator (0: none):
  // the innermost area around the item it opened on, or the area itself when it opened over
  // nothing with a menu of its own. The frame open() ran in (a frame's one request to open a
  // menu is then taken), and how and where (the pointer) it opened.
  std::vector<ImGuiID> areas;
  ImGuiID area = 0;
  int opened_frame = -1;
  const char *via = "pointer";
  ImVec2 at;
  bool taken() const { return opened_frame == ImGui::GetFrameCount(); }

  // The menu open, and what it offers.
  ImGuiID host = 0;
  Kind kind = Kind::Text;
  std::string copy; // Copy's: a text's; a text view's line under the pointer; a selection's
  std::string all;  // Select text's (a text view's Copy all's too)
  std::string part; // a text's or a text view's part selected in place (TextSelection), if any
  // A field's: its id, text and selection [a, b) when the menu opened, whether it is a password's,
  // and where it is (a refused Paste's hint goes under it).
  ImGuiID field = 0;
  std::string text;
  int a = 0, b = 0;
  bool masked = false;
  ImVec2 field_min, field_max;
  FieldAction action;  // what the menu asked of its field
  bool pushed = false; // begin() made the menu's items take no click (held)

  // next_item_copy's text, for the next item.
  std::string next_copy;
  bool have_next_copy = false;

  // §5.29 a picture's: what its Save saves; and in a browser, whether its Save item is under the
  // pointer this frame, and whether the page was last told it is (browser_save_arm).
  cvc::ariadne::MediaSave save;
  bool save_arm_now = false, save_armed = false;

  // A long press (a finger held still kLongPress s) opens the menu of the item under it. The menu
  // takes no click until the finger has lifted: the release would pick what opened under it.
  bool long_press = false;
  bool held = false;

  // Select text: the text in a read-only field, to select a part of it and copy that.
  std::string select;
  bool select_open = false;
  bool select_focus = false; // it has just opened: it takes the focus
  bool select_all = false;   // Select all: the field selects all once it has the focus

  // A refused browser Paste: what to do instead, shown under the field until hint_until.
  std::string hint;
  double hint_until = -1.0;
  ImVec2 hint_at;

  // The browser's (clipboard::arm): the menu item under the pointer this frame, and the one the
  // page was last told of.
  ImGuiID arm_now = 0, armed = 0;
  std::string arm_copy;
  bool arm_has_copy = false, arm_paste = false;

  // In a browser a field's right-click opens the browser's own menu (clipboard::Field): the field
  // under the mouse this frame, and the one the page was last told of.
  cvc::gl::clipboard::Field over_now, over_told;
  bool has_over_now = false, has_over_told = false;

  // The texts drawn this frame, per id-stack key: each one's place among them (text_id).
  int frame = -1;
  std::unordered_map<ImGuiID, int> seen;

  // A part of a text selected in place, with a drag.
  TextSelection sel;

  ImGuiBackend *be = nullptr; // its context_item_drawn

  const char *mod() const { return ImGui::GetIO().ConfigMacOSXBehaviors ? "Cmd+" : "Ctrl+"; }

  // The item just drawn, labelled LABEL, for a test (context_item_drawn).
  void drawn(const char *label) const {
    const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
    const float r[4] = {lo.x, lo.y, hi.x, hi.y};
    be->context_item_drawn(label, r);
  }
  bool item(const char *label, const char *shortcut, bool enabled) const {
    const bool clicked = ImGui::MenuItem(label, shortcut, false, enabled);
    drawn(label);
    return clicked;
  }

  ImGuiID text_id() { return nth_id("##cvc.copy"); }
  ImGuiID save_id() { return nth_id("##cvc.save"); } // §5.29 a picture's, as a text's
  ImGuiID nth_id(const char *what) {
    if (frame != ImGui::GetFrameCount()) {
      frame = ImGui::GetFrameCount();
      seen.clear();
    }
    const ImGuiID key = ImGui::GetID(what);
    const int nth = seen[key]++;
    return ImHashData(&nth, sizeof nth, key);
  }

  // A right-click on the item just drawn (or its window), or a long press on it. A popup over it
  // does not stop a right-click, so one on another item moves the menu there.
  bool requested(bool window) const {
    const ImGuiHoveredFlags f =
        ImGuiHoveredFlags_AllowWhenBlockedByPopup | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem;
    const bool over = window ? ImGui::IsWindowHovered(f) : ImGui::IsItemHovered(f);
    return over && (ImGui::IsMouseReleased(ImGuiMouseButton_Right) || long_press);
  }

  void open(ImGuiID id) {
    host = id;
    ImGui::OpenPopupEx(id);
    via = long_press ? "touch" : ImGui::IsMouseReleased(ImGuiMouseButton_Right) ? "pointer" : "key";
    held = long_press;
    long_press = false; // the item under the finger has it
    area = areas.empty() ? 0 : areas.back(); // §5.30 the document's items around it join it
    opened_frame = ImGui::GetFrameCount();
    at = ImGui::GetIO().MousePos;
  }

  bool begin(ImGuiID id) {
    if (host != id || !ImGui::IsPopupOpen(id, ImGuiPopupFlags_None))
      return false;
    if (!ImGui::BeginPopupEx(id, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar |
                                     ImGuiWindowFlags_NoSavedSettings))
      return false;
    pushed = held;
    if (pushed) // looks as it does, but takes no click
      ImGui::PushItemFlag(ImGuiItemFlags_Disabled, true);
    // Escape closes it (ImGui does so itself only with its keyboard navigation on, which the
    // overlay leaves off).
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
      ImGui::CloseCurrentPopup();
    return true;
  }
  void end() {
    if (pushed)
      ImGui::PopItemFlag();
    pushed = false;
    ImGui::EndPopup();
  }

  // The item just drawn is under the pointer: what a pointer release over it copies or pastes.
  void arm_item(const std::string *text, bool paste) {
    if (!ImGui::IsItemHovered())
      return;
    arm_now = ImGui::GetItemID();
    arm_has_copy = text != nullptr;
    if (text)
      arm_copy = *text;
    arm_paste = paste;
  }

  // A menu item that copies TEXT.
  bool copy_item(const char *label, const char *shortcut, const std::string &t, bool enabled) {
    const bool clicked = item(label, shortcut, enabled);
    if (enabled)
      arm_item(&t, false);
    if (clicked)
      ImGui::SetClipboardText(t.c_str());
    return clicked;
  }

  void open_select(const std::string &t) {
    select = t;
    select_open = true;
    select_focus = true;
    select_all = false;
  }

  void start(FieldAction::Op op) {
    action = FieldAction{};
    action.op = op;
    action.field = field;
    action.a = a;
    action.b = b;
  }

  // The open menu's items.
  void draw() {
    const std::string m = mod();
    switch (kind) {
    case Kind::Field: {
      const std::string part = b > a ? text.substr(a, b - a) : text; // the selection, else all
      const bool can = !masked && !part.empty();
      if (copy_item("Cut", (m + "X").c_str(), part, can))
        start(FieldAction::Op::Cut);
      copy_item("Copy", (m + "C").c_str(), part, can);
      const bool paste = item("Paste", (m + "V").c_str(), clipboard::canPaste());
      arm_item(nullptr, true);
      if (paste) {
        start(FieldAction::Op::Paste);
        if (be->clipboard_read_is_async()) {
          action.ticket = be->clipboard_begin_read();
        } else {
          const char *t = ImGui::GetClipboardText();
          action.text = t ? t : "";
        }
      }
      ImGui::Separator();
      if (item("Select all", (m + "A").c_str(), !text.empty()))
        start(FieldAction::Op::SelectAll);
      break;
    }
    case Kind::TextView:
      if (!part.empty()) // the part selected in it
        copy_item("Copy", (m + "C").c_str(), part, true);
      if (!copy.empty())
        copy_item("Copy line", nullptr, copy, true);
      copy_item("Copy all", nullptr, all, !all.empty());
      ImGui::Separator();
      if (item("Select text...", nullptr, !all.empty()))
        open_select(all);
      break;
    case Kind::Text:
      if (!part.empty()) // the part selected in it, else all of it
        copy_item("Copy", (m + "C").c_str(), part, true);
      else
        copy_item("Copy", nullptr, copy, !copy.empty());
      if (item("Select text...", nullptr, !all.empty()))
        open_select(all);
      break;
    case Kind::Selection:
      copy_item("Copy", (m + "C").c_str(), copy, !copy.empty());
      if (item("Select all", (m + "A").c_str(), !select.empty()))
        select_all = true;
      break;
    case Kind::Document: // §5.30 only the items the core adds
      break;
    case Kind::Save: { // §5.29 the core saves it, from its next drain
      const bool clicked = item(save.video ? "Save video..." : "Save image...", nullptr, true);
      if (ImGui::IsItemHovered())
        save_arm_now = true; // a browser page's release over it downloads it, inside the click
      if (clicked)
        be->media_save_chosen(save);
      break;
    }
    }
  }

  // Field ID's selection [lo, hi) in its text T, in bytes: ImGui's while it is being edited, else
  // the cursor after its text.
  static void selection_of(ImGuiID id, const std::string &t, int &lo, int &hi) {
    lo = hi = static_cast<int>(t.size());
    ImGuiInputTextState *st = ImGui::GetActiveID() == id ? ImGui::GetInputTextState(id) : nullptr;
    if (!st)
      return;
    lo = st->HasSelection() ? st->GetSelectionStart() : st->GetCursorPos();
    hi = st->HasSelection() ? st->GetSelectionEnd() : lo;
    if (lo > hi)
      std::swap(lo, hi);
    lo = ImClamp(lo, 0, static_cast<int>(t.size()));
    hi = ImClamp(hi, lo, static_cast<int>(t.size()));
  }
  static bool same(const cvc::gl::clipboard::Field &x, const cvc::gl::clipboard::Field &y) {
    for (int i = 0; i < 4; ++i)
      if (x.rect[i] != y.rect[i])
        return false;
    return x.id == y.id && x.a == y.a && x.b == y.b && x.masked == y.masked &&
           x.multiline == y.multiline && x.view[0] == y.view[0] && x.view[1] == y.view[1] &&
           x.text == y.text;
  }

  // A field's menu, after the field (id ID, showing T; a password's: PW; one that keeps line
  // breaks: MULTILINE). In a browser a right-click of the mouse opens the browser's own menu
  // instead (clipboard::Field): the page is told of the field under the mouse (end_frame), and
  // when its press put the page's editor there, no menu of ours opens.
  void field_menu(ImGuiID id, const std::string &t, bool pw, bool multiline) {
    const ImGuiID menu = ImHashStr("##cvc.menu", 0, id);
    const ImGuiIO &io = ImGui::GetIO();
    const bool active = ImGui::GetActiveID() == id;
    const bool keyboard = active && (ImGui::IsKeyPressed(ImGuiKey_Menu, false) ||
                                     (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_F10, false)));
    const bool browsers = be->field_menu_is_browsers();
    const ImGuiHoveredFlags over =
        ImGuiHoveredFlags_AllowWhenBlockedByPopup | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem;
    if (browsers && io.MouseSource == ImGuiMouseSource_Mouse && ImGui::IsItemHovered(over)) {
      cvc::gl::clipboard::Field &f = over_now;
      f.id = id;
      f.text = t;
      selection_of(id, t, f.a, f.b);
      f.masked = pw;
      f.multiline = multiline;
      const ImVec2 lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
      f.rect[0] = lo.x;
      f.rect[1] = lo.y;
      f.rect[2] = hi.x;
      f.rect[3] = hi.y;
      f.view[0] = io.DisplaySize.x;
      f.view[1] = io.DisplaySize.y;
      has_over_now = true;
    }
    const bool browser_menu = browsers && !long_press &&
                              ImGui::IsMouseReleased(ImGuiMouseButton_Right) &&
                              be->field_menu_taken(id);
    if ((requested(false) && !browser_menu) || keyboard) {
      kind = Kind::Field;
      field = id;
      text = t;
      masked = pw;
      field_min = ImGui::GetItemRectMin();
      field_max = ImGui::GetItemRectMax();
      selection_of(id, t, a, b);
      open(menu);
    }
    if (begin(menu)) {
      draw();
      end();
    }
  }

  // Before field ID is drawn: the action its menu asked of it, once it can be done (a browser's
  // Paste: once the clipboard answered; while the browser asks the user, the field says so), the
  // focus asked back for it. Null: none.
  FieldAction *field_action(ImGuiID id) {
    if (action.op == FieldAction::Op::None || action.field != id)
      return nullptr;
    if (action.ticket != 0) {
      std::string t;
      const clipboard::ReadState st = be->clipboard_poll_read(action.ticket, t);
      const double now = ImGui::GetTime();
      if (action.waiting < 0.0)
        action.waiting = now;
      const bool waited = now - action.waiting >= kAskHint;
      if (st == clipboard::ReadState::Pending && now - action.waiting > kReadGiveUp) {
        action = FieldAction{}; // never answered: given up
        hint_until = -1.0;
        return nullptr;
      }
      if (st == clipboard::ReadState::Pending) {
        if (waited) { // the browser is asking: say so, under the field, while it does
          hint = std::string("Click the browser's Paste button to paste (or press ") + mod() + "V)";
          hint_until = now + 0.25;
          hint_at = ImVec2(field_min.x, field_max.y + 2.0f);
        }
        return nullptr;
      }
      action.ticket = 0;
      if (waited)
        hint_until = -1.0; // answered: that hint goes
      if (st == clipboard::ReadState::Done) {
        action.text = t;
      } else { // refused: the field takes the focus, for the keyboard's paste
        action.op = FieldAction::Op::Focus;
        hint = std::string("The browser did not give the clipboard: press ") + mod() + "V to paste";
        hint_until = ImGui::GetTime() + 5.0;
        hint_at = ImVec2(field_min.x, field_max.y + 2.0f);
      }
    }
    if (ImGui::GetActiveID() != id) {
      if (!action.asked) {
        ImGui::SetKeyboardFocusHere();
        action.asked = true;
      }
      if (++action.frames > kFocusFrames) { // the field never took it (gone, or another took it)
        action.op = FieldAction::Op::None;
        return nullptr;
      }
    }
    return &action;
  }

  // The selection in the Select text field ID, else all of its text.
  std::string selected(ImGuiID id) const {
    const ImGuiInputTextState *st = ImGui::GetInputTextState(id);
    if (!st || !st->HasSelection())
      return select;
    int lo = st->GetSelectionStart(), hi = st->GetSelectionEnd();
    if (lo > hi)
      std::swap(lo, hi);
    lo = ImClamp(lo, 0, static_cast<int>(select.size()));
    hi = ImClamp(hi, lo, static_cast<int>(select.size()));
    return select.substr(static_cast<std::size_t>(lo), static_cast<std::size_t>(hi - lo));
  }

  void begin_frame() {
    const ImGuiIO &io = ImGui::GetIO();
    if (held && !io.MouseDown[ImGuiMouseButton_Left] && !io.MouseReleased[ImGuiMouseButton_Left])
      held = false; // lifted a frame ago: the menu takes clicks again
    long_press = io.MouseSource == ImGuiMouseSource_TouchScreen &&
                 io.MouseDown[ImGuiMouseButton_Left] &&
                 io.MouseDownDuration[ImGuiMouseButton_Left] >= kLongPress &&
                 io.MouseDownDurationPrev[ImGuiMouseButton_Left] < kLongPress &&
                 !ImGui::IsMouseDragPastThreshold(ImGuiMouseButton_Left);
    // What the browser's own menu did to a field (clipboard::Field): the field takes it, once it
    // has the focus again (field_action).
    cvc::gl::clipboard::Field f;
    if (be->field_menu_is_browsers() && be->field_menu_poll(f)) {
      action = FieldAction{};
      action.op = FieldAction::Op::Set;
      action.field = f.id;
      action.text = std::move(f.text);
      action.a = f.a;
      action.b = f.b;
      hint_until = -1.0;
    }
  }

  // The Select text window: the text in a read-only field, word-wrapped, with Copy (the selection,
  // or all of it), Select all and Close, and the same two in the field's own menu.
  void draw_select() {
    if (!select_open)
      return;
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    const ImGuiStyle &st = ImGui::GetStyle();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(
        ImVec2(ImMin(vp->WorkSize.x * 0.9f, 36.0f * ImGui::GetFontSize()), 0.0f),
        ImGuiCond_Appearing);
    if (select_focus)
      ImGui::SetNextWindowFocus();
    select_focus = false;
    bool shown = true; // its X clears it
    if (ImGui::Begin("Select text###cvc.select", &shown,
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse)) {
      const float w = ImGui::GetContentRegionAvail().x;
      const float th = ImGui::CalcTextSize(select.c_str(), nullptr, false,
                                           ImMax(w - 2.0f * st.FramePadding.x - st.ScrollbarSize,
                                                 ImGui::GetFontSize()))
                           .y;
      const float h = ImClamp(th + 2.0f * st.FramePadding.y + ImGui::GetTextLineHeight(),
                              2.0f * ImGui::GetFrameHeight(), ImMax(vp->WorkSize.y * 0.6f, 1.0f));
      const ImGuiID id = ImGui::GetID("##cvc.select.text");
      if (select_all && ImGui::GetActiveID() != id)
        ImGui::SetKeyboardFocusHere();
      ImGui::InputTextMultiline("##cvc.select.text", select.data(), select.size() + 1,
                                ImVec2(-FLT_MIN, h),
                                ImGuiInputTextFlags_ReadOnly | ImGuiInputTextFlags_WordWrap);
      if (select_all && ImGui::GetActiveID() == id)
        if (ImGuiInputTextState *s = ImGui::GetInputTextState(id)) {
          s->SelectAll();
          select_all = false;
        }
      const ImGuiID menu = ImHashStr("##cvc.menu", 0, id);
      if (requested(false)) {
        kind = Kind::Selection;
        copy = selected(id);
        open(menu);
      }
      if (begin(menu)) {
        draw();
        end();
      }
      const std::string part = selected(id);
      if (ImGui::Button("Copy##cvc.select"))
        ImGui::SetClipboardText(part.c_str());
      drawn("Copy##cvc.select");
      arm_item(&part, false);
      ImGui::SameLine();
      if (ImGui::Button("Select all##cvc.select"))
        select_all = true;
      drawn("Select all##cvc.select");
      ImGui::SameLine();
      if (ImGui::Button("Close##cvc.select"))
        shown = false;
      drawn("Close##cvc.select");
      if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
          ImGui::GetActiveID() != id && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        shown = false;
    }
    ImGui::End();
    if (!shown) {
      select_open = false;
      select.clear();
    }
  }

  void end_frame() {
    draw_select();
    if (hint_until > ImGui::GetTime()) {
      if (fit_tip::begin_at(hint_at, hint.c_str())) { // moved in to stay inside the viewport
        ImGui::TextUnformatted(hint.c_str());
        drawn(hint.c_str());
        fit_tip::end();
      }
    }
    if (arm_now != armed) { // the page's pointer release does what the item under it does
      clipboard::arm(arm_now && arm_has_copy ? &arm_copy : nullptr, arm_now && arm_paste);
      armed = arm_now;
    }
    arm_now = 0;
    // The field under the mouse, for the page's right press (clipboard::Field).
    if (has_over_now != has_over_told || (has_over_now && !same(over_now, over_told))) {
      be->field_menu_arm(has_over_now ? &over_now : nullptr);
      over_told = over_now;
      has_over_told = has_over_now;
    }
    has_over_now = false;
#ifdef __EMSCRIPTEN__
    if (save_arm_now != save_armed) { // §5.29 so does it over a Save item
      const std::string key = cvc::ariadne::media_save_key(save);
      cvc::ariadne::browser_save_arm(save_arm_now ? &key : nullptr);
      save_armed = save_arm_now;
    }
#endif
    save_arm_now = false;
    sel.end_frame(); // last: after every item that may take this frame's press
  }
};
#else
struct ImGuiBackend::ContextMenus {};
#endif

ImGuiBackend::ContextMenus &ImGuiBackend::context_menus() {
  if (!m_menus) {
    m_menus = std::make_shared<ContextMenus>();
#ifdef CVC_ENABLE_IMGUI
    m_menus->be = this;
#endif
  }
  return *m_menus;
}

void ImGuiBackend::next_item_copy(const std::string &text) {
#ifdef CVC_ENABLE_IMGUI
  ContextMenus &cm = context_menus();
  cm.next_copy = text;
  cm.have_next_copy = true;
#else
  (void)text;
#endif
}

void ImGuiBackend::item_save(const cvc::ariadne::MediaSave &m) {
#ifdef CVC_ENABLE_IMGUI
  ContextMenus &cm = context_menus();
  const ImGuiID id = cm.save_id();
  if (cm.requested(false)) {
    cm.kind = ContextMenus::Kind::Save;
    cm.save = m;
    cm.open(id);
#ifdef __EMSCRIPTEN__
    media_save_prepare(m); // the page fetches it while the pointer goes to Save
#endif
  }
  if (cm.begin(id)) {
    cm.draw();
    cm.end();
  }
#else
  (void)m;
#endif
}

void ImGuiBackend::copy_menu(const std::string &shown, bool menu_item) {
#ifdef CVC_ENABLE_IMGUI
  ContextMenus &cm = context_menus();
  const bool given = cm.have_next_copy;
  cm.have_next_copy = false;
  if (menu_item && !given)
    return;
  const ImGuiID id = cm.text_id();
  if (cm.requested(false)) {
    cm.kind = ContextMenus::Kind::Text;
    cm.copy = given ? cm.next_copy : shown;
    cm.all = cm.copy;
    const std::string *part = menu_item ? nullptr : cm.sel.part_of_last();
    cm.part = part ? *part : std::string();
    cm.open(id);
  }
  if (cm.begin(id)) {
    cm.draw();
    cm.end();
  }
#else
  (void)shown;
  (void)menu_item;
#endif
}

void ImGuiBackend::end_frame() {
#ifdef CVC_ENABLE_IMGUI
  context_menus().end_frame();
#endif
}

ariadne::Capabilities ImGuiBackend::capabilities() const {
  ariadne::Capabilities c;
  c.windows = true;
  c.menubar = true;
  c.mouse = true;
  c.keyboard = true;
  c.color = true;
  c.glsl = true;       // the UI can draw GLSL (a shader_canvas; the scene's are the adapter's)
  c.view_embed = true; // render-to-texture views (roadmap §9.6)
  c.owns_loop = false; // guest mode: VTK's render pass drives Runtime::render()
  c.bitmap = true;     // image widgets draw as GL textures
  c.item_groups = true;
  c.clipboard = cvc::gl::clipboard::canCopy();
  c.fullscreen = static_cast<bool>(m_setFullscreen);
  c.fullscreen_view = true;
  c.maximize = true;
  c.badge = true;
  c.rich_text = true;
  c.button_icon = true;
  c.button_selected = true;
  c.context_menu = true;
  c.menu_icon = true;
  c.raise_behind = true; // to the display front with no SetNextWindowFocus
  c.popups = true;       // begin_popup: tf_editor's colour and file dialogs (CV8c)
  return c;
}

bool ImGuiBackend::begin_main_menu_bar() { return ui::BeginMainMenuBar(); }
void ImGuiBackend::end_main_menu_bar() { ui::EndMainMenuBar(); }
bool ImGuiBackend::begin_menu(const char *label) {
  const bool open = ui::BeginMenu(label);
  probe_menu_item(label);
  return open;
}
void ImGuiBackend::probe_menu_item(const char *label) {
#ifdef CVC_ENABLE_IMGUI
  if (!m_menuItemProbe || ImGui::GetCurrentContext() == nullptr)
    return;
  const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
  const float rect[4] = {a.x, a.y, b.x, b.y};
  m_menuItemProbe(label ? label : "", rect);
#else
  (void)label;
#endif
}
void ImGuiBackend::end_menu() { ui::EndMenu(); }

#ifdef CVC_ENABLE_IMGUI
namespace {
// The tray's badge: the font at this fraction of the bar's.
constexpr float kBadgeScale = 0.68f;

ImVec2 badge_size(const std::string &badge) {
  const float fs = ImGui::GetFontSize() * kBadgeScale;
  const ImVec2 t = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0f, badge.c_str());
  const float h = fs + 2.0f;
  return ImVec2(std::max(h, t.x + fs * 0.6f), h); // a pill, round with one digit
}

// A tray glyph is drawn larger than the bar's text: the symbol fonts it falls back on draw theirs
// small beside the letters of a UI font. Text (the clock's time) is drawn as the bar's text is.
constexpr float kGlyphScale = 1.3f;
struct GlyphFont {
  explicit GlyphFont(const ariadne::Backend::TrayIcon &t) : on(!t.text) {
    if (on)
      ImGui::PushFont(nullptr, ImGui::GetStyle().FontSizeBase * kGlyphScale);
  }
  ~GlyphFont() {
    if (on)
      ImGui::PopFont();
  }
  GlyphFont(const GlyphFont &) = delete;
  GlyphFont &operator=(const GlyphFont &) = delete;
  bool on;
};

// Put the bar's cursor at (x, y) for tray icon `t`, y being the bar's line; a larger glyph is
// raised by half of what it adds, so it sits centred on the bar's text line.
void place_icon(float x, float y, const ariadne::Backend::TrayIcon &t) {
  const float raise = t.text ? 0.0f : ImGui::GetFontSize() * (kGlyphScale - 1.0f) * 0.5f;
  ImGui::SetCursorScreenPos(ImVec2(x, y - raise));
}

// What the icon's item is labelled: its glyph, or, for a picture ImGui draws itself (the bell: its
// fonts have none), blanks as wide as the picture, with an id.
std::string icon_label(const ariadne::Backend::TrayIcon &t) {
  if (!t.picture.empty())
    return "    ##tray.pic." + t.picture;
  if (t.icon == "bell")
    return "   ##tray.bell";
  return t.glyph;
}

float glyph_width(const ariadne::Backend::TrayIcon &t) {
  const GlyphFont font(t);
  return ImGui::CalcTextSize(icon_label(t).c_str(), nullptr, true).x;
}

// §5.24 a bell over the icon that starts at x in the bar `win`, in the text's colour: a dome on a
// rim, a knob on top and the clapper under it.
void draw_bell(ImGuiWindow *win, float x, const ariadne::Backend::TrayIcon &t) {
  if (t.icon != "bell")
    return;
  const ImGuiStyle &st = ImGui::GetStyle();
  const ImRect bar = win->MenuBarRect();
  const float s = ImGui::GetFontSize() * 1.05f;
  const float cx = x + st.ItemSpacing.x * 0.5f + glyph_width(t) * 0.5f;
  const float cy = (bar.Min.y + bar.Max.y) * 0.5f - s * 0.04f;
  const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
  ImDrawList *dl = win->DrawList;
  dl->PathLineTo(ImVec2(cx - s * 0.40f, cy + s * 0.24f));
  dl->PathLineTo(ImVec2(cx - s * 0.30f, cy - s * 0.04f));
  dl->PathArcTo(ImVec2(cx, cy - s * 0.04f), s * 0.30f, IM_PI, 2.0f * IM_PI, 12);
  dl->PathLineTo(ImVec2(cx + s * 0.40f, cy + s * 0.24f));
  dl->PathFillConcave(col);
  dl->AddRectFilled(ImVec2(cx - s * 0.46f, cy + s * 0.22f), ImVec2(cx + s * 0.46f, cy + s * 0.30f),
                    col, s * 0.04f);
  dl->AddCircleFilled(ImVec2(cx, cy - s * 0.37f), s * 0.06f, col);
  dl->AddCircleFilled(ImVec2(cx, cy + s * 0.37f), s * 0.08f, col);
}

// §5.22 a tray icon's picture (an avatar: round, already shaped by the core) over the icon that
// starts at x in the bar `win`, as tall as the bar's line less a pixel above and below, centred
// where the glyph would be.
void draw_tray_picture(ImGuiWindow *win, float x, const ariadne::Backend::TrayIcon &t,
                       unsigned int tex) {
  if (t.picture.empty() || tex == 0)
    return;
  const ImGuiStyle &st = ImGui::GetStyle();
  const ImRect bar = win->MenuBarRect();
  const float s = std::max(8.0f, bar.GetHeight() - 2.0f);
  const float cx = x + st.ItemSpacing.x * 0.5f + glyph_width(t) * 0.5f;
  const float cy = (bar.Min.y + bar.Max.y) * 0.5f;
  win->DrawList->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)),
                          ImVec2(cx - s * 0.5f, cy - s * 0.5f),
                          ImVec2(cx + s * 0.5f, cy + s * 0.5f));
}

// What a tray icon takes in the bar: its glyph laid out as a menubar item lays out its label
// (half the item spacing before it, twice after), and its badge, which overhangs the glyph's top
// right corner.
float tray_icon_width(const ariadne::Backend::TrayIcon &t) {
  const ImGuiStyle &st = ImGui::GetStyle();
  float w = glyph_width(t) + st.ItemSpacing.x * 2.0f;
  if (!t.badge.empty())
    w += badge_size(t.badge).x - ImGui::GetFontSize() * 0.15f;
  return w;
}

// A colour that was fixed before themes (docs/roadmap/ARIADNE_THEMES.md 5.2), as the look has it:
// the role's, unless there is no look or the look is `default` (native) and leaves the role as it
// was, where today's stands.
ImU32 look_color(const ariadne::UiLook *look, ariadne::UiRole role, ImU32 today) {
  if (!look || (look->native && !look->overridden.test(static_cast<std::size_t>(role))))
    return today;
  return ui_color_u32(look->role(role));
}

// The badge over the icon that starts at x in the bar `win`: just past the glyph, at the top. Its
// tone is the look's info, warning or error, its text the tone's on_ role.
void draw_badge(ImGuiWindow *win, float x, const ariadne::Backend::TrayIcon &t,
                const ariadne::UiLook *look) {
  if (t.badge.empty())
    return;
  const ImGuiStyle &st = ImGui::GetStyle();
  const float fs = ImGui::GetFontSize() * kBadgeScale;
  const ImVec2 sz = badge_size(t.badge);
  const float glyph_end = x + st.ItemSpacing.x * 0.5f + glyph_width(t);
  const ImRect bar = win->MenuBarRect();
  const ImVec2 p0(glyph_end - ImGui::GetFontSize() * 0.15f, bar.Min.y + 1.0f);
  const ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
  using R = ariadne::UiRole;
  const ImU32 kTone[] = {IM_COL32(64, 140, 240, 255), IM_COL32(235, 160, 40, 255),
                         IM_COL32(225, 64, 64, 255)};
  const R kRole[] = {R::info, R::warning, R::error};
  const R kOn[] = {R::on_info, R::on_warning, R::on_error};
  const int i = t.tone < 0 ? 0 : (t.tone > 2 ? 2 : t.tone);
  const ImU32 bg = look_color(look, kRole[i], kTone[i]);
  win->DrawList->AddRectFilled(p0, p1, bg, sz.y * 0.5f);
  const ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(fs, FLT_MAX, 0.0f, t.badge.c_str());
  win->DrawList->AddText(ImGui::GetFont(), fs,
                         ImVec2(p0.x + (sz.x - ts.x) * 0.5f, p0.y + (sz.y - ts.y) * 0.5f),
                         look_color(look, kOn[i], IM_COL32(255, 255, 255, 255)), t.badge.c_str());
}
} // namespace
#endif

// The tray, right-aligned in the menubar: as many of the last icons as fit between the menus and
// the bar's right edge, with room for the overflow icon when not all do. The menus never yield:
// with no room even for the overflow icon, the tray is not drawn.
int ImGuiBackend::begin_tray(const std::vector<TrayIcon> &icons) {
#ifdef CVC_ENABLE_IMGUI
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  if (!win || !(win->Flags & ImGuiWindowFlags_MenuBar))
    return -1;
  const ImGuiStyle &st = ImGui::GetStyle();
  const float left = win->DC.CursorPos.x + st.ItemSpacing.x * 2.0f; // a gap after the menus
  float right = win->MenuBarRect().Max.x - st.ItemSpacing.x * 0.5f;
  if (m_trayFrame == ImGui::GetFrameCount()) // a second bar's tray: left of the first one's
    right = std::min(right, m_trayLeft - st.ItemSpacing.x);
  const int n = static_cast<int>(icons.size());
  float total = 0.0f;
  int fit = 0;
  while (fit < n) {
    const float w = tray_icon_width(icons[n - 1 - fit]);
    if (left + total + w > right)
      break;
    total += w;
    ++fit;
  }
  m_trayShown = true;
  if (fit < n) { // the rest go in the overflow icon, which needs its own room
    TrayIcon more;
    more.glyph = "\xC2\xBB"; // a right guillemet
    // Its own room, and its badge's.
    const float mw = tray_icon_width(more) + ImGui::GetFontSize();
    while (fit > 0 && left + total + mw > right)
      total -= tray_icon_width(icons[n - fit--]);
    if (left + total + mw > right)
      m_trayShown = false;
    total += mw;
  }
  m_trayX = right - total;
  m_trayY = ImGui::GetCursorScreenPos().y;
  m_menusEndX = win->DC.CursorPos.x;
  m_menusEndY = win->DC.CursorPos.y;
  m_trayOpen = true;
  if (m_trayShown) {
    m_trayFrame = ImGui::GetFrameCount();
    m_trayLeft = m_trayX;
  }
  return m_trayShown ? fit : 0;
#else
  (void)icons;
  return -1;
#endif
}

bool ImGuiBackend::tray_button(const TrayIcon &icon) {
#ifdef CVC_ENABLE_IMGUI
  if (!m_trayShown)
    return false;
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  const float x = m_trayX;
  place_icon(x, m_trayY, icon);
  m_trayX += tray_icon_width(icon);
  bool clicked = false;
  {
    const GlyphFont font(icon);
    clicked = ImGui::MenuItem(icon_label(icon).c_str());
  }
  draw_bell(win, x, icon);
  if (!icon.picture.empty()) {
    int W = 0, H = 0;
    draw_tray_picture(win, x, icon, image_texture(icon.picture.c_str(), W, H));
  }
  draw_badge(win, x, icon, m_look.get());
  return clicked;
#else
  (void)icon;
  return false;
#endif
}

bool ImGuiBackend::begin_tray_menu(const TrayIcon &icon) {
#ifdef CVC_ENABLE_IMGUI
  if (!m_trayShown)
    return false;
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  const float x = m_trayX;
  place_icon(x, m_trayY, icon);
  m_trayX += tray_icon_width(icon);
  bool open = false;
  {
    const GlyphFont font(
        icon); // popped inside the menu, if it opened: its items are in the bar's font
    open = ImGui::BeginMenu(icon_label(icon).c_str());
  }
  draw_bell(win, x, icon); // on the bar, though an open menu is now the current window
  if (!icon.picture.empty()) {
    int W = 0, H = 0;
    draw_tray_picture(win, x, icon, image_texture(icon.picture.c_str(), W, H));
  }
  draw_badge(win, x, icon, m_look.get());
  return open;
#else
  (void)icon;
  return false;
#endif
}

void ImGuiBackend::end_tray_menu() { ui::EndMenu(); }
void ImGuiBackend::end_tray() {
  m_trayShown = false;
#ifdef CVC_ENABLE_IMGUI
  if (m_trayOpen) // back to where the menus ended
    if (ImGuiWindow *win = ImGui::GetCurrentWindow();
        win && (win->Flags & ImGuiWindowFlags_MenuBar))
      win->DC.CursorPos = ImVec2(m_menusEndX, m_menusEndY);
#endif
  m_trayOpen = false;
}

// §5.23 the menus as BeginMenu lays a bar's titles out (half the item spacing before the label,
// twice after it, then back half), from where the bar's first menu goes; then the gap and the tray
// as begin_tray lays them out, against the bar's right edge.
bool ImGuiBackend::menus_fit(const std::vector<std::string> &titles,
                             const std::vector<TrayIcon> &tray) {
#ifdef CVC_ENABLE_IMGUI
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  if (!win || !(win->Flags & ImGuiWindowFlags_MenuBar))
    return true;
  const ImGuiStyle &st = ImGui::GetStyle();
  float x = win->DC.CursorPos.x;
  for (const std::string &t : titles)
    x += ImGui::CalcTextSize(t.c_str(), nullptr, true).x + st.ItemSpacing.x * 2.0f;
  if (!tray.empty())
    x += st.ItemSpacing.x * 2.0f;
  for (const TrayIcon &t : tray)
    x += tray_icon_width(t);
  float right = win->MenuBarRect().Max.x - st.ItemSpacing.x * 0.5f;
  if (m_trayFrame == ImGui::GetFrameCount()) // an earlier bar's tray is there
    right = std::min(right, m_trayLeft - st.ItemSpacing.x);
  return x <= right;
#else
  (void)titles;
  (void)tray;
  return true;
#endif
}

bool ImGuiBackend::next_window_maximize(bool *maximized) {
  m_maximize = maximized;
  return true;
}

void ImGuiBackend::next_window_resizable(bool resizable) { m_resizable = resizable; }
void ImGuiBackend::next_window_drag_anywhere(bool anywhere) { m_dragAnywhere = anywhere; }

// §5.32 a modal window comes next. The shade is drawn now, before the core sets anything for the
// modal window's Begin (a raise's SetNextWindowFocus): a window over the whole view, over every
// window drawn so far, that dims them and takes the pointer they would get. begin_window then puts
// the modal window over the shade. A second modal window this frame draws the shade again, over the
// first: only the top one is clear.
void ImGuiBackend::next_window_modal() {
  m_modal = true;
#ifdef CVC_ENABLE_IMGUI
  const ImGuiViewport *vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->Pos, ImGuiCond_Always);
  ImGui::SetNextWindowSize(vp->Size, ImGuiCond_Always);
  // The shade is the look's scrim (5.2); `default`'s is today's.
  ImGui::PushStyleColor(ImGuiCol_WindowBg,
                        look_color(m_look.get(), ariadne::UiRole::scrim, IM_COL32(0, 0, 0, 89)));
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::Begin(kModalShade, nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus);
  ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
  ImGui::End();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor();
#endif
}

#ifdef CVC_ENABLE_IMGUI
namespace {
// §5.9 where the maximize button goes in a window's title bar: left of its close button (and of a
// collapse arrow on the right), the size of ImGui's own, so the two read as one row.
ImRect maximize_button_rect(const ImGuiWindow *win, bool has_close) {
  const ImGuiContext &g = *GImGui;
  const ImGuiStyle &st = g.Style;
  const float sz = g.FontSize;
  const ImRect bar = win->TitleBarRect();
  float right = bar.Max.x - st.FramePadding.x;
  if (has_close)
    right -= sz + st.ItemInnerSpacing.x;
  if (st.WindowMenuButtonPosition == ImGuiDir_Right && !(win->Flags & ImGuiWindowFlags_NoCollapse))
    right -= sz + st.ItemInnerSpacing.x;
  return ImRect(ImVec2(right - sz, bar.Min.y + st.FramePadding.y),
                ImVec2(right, bar.Min.y + st.FramePadding.y + sz));
}

// §5.9 the square button in a window's title bar: it flips *maximized. An item over the title bar,
// clipped to it, as ImGui's own close button is, so a press on it is the button's and doesn't start
// a move. Restoring, it is two squares, one behind the other. The window's last item (its title
// bar) is left as it was.
void maximize_button(bool *maximized, bool has_close) {
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  if (!win || (win->Flags & ImGuiWindowFlags_NoTitleBar))
    return;
  ImGuiContext &g = *GImGui;
  const ImGuiStyle &st = g.Style;
  const float sz = g.FontSize;
  const ImRect bar = win->TitleBarRect();
  const ImRect bb = maximize_button_rect(win, has_close);
  const ImGuiLastItemData last = g.LastItemData;
  ImGui::PushClipRect(bar.Min, bar.Max, false);
  const ImGuiID id = win->GetID("#MAXIMIZE");
  if (ImGui::ItemAdd(bb, id, nullptr, ImGuiItemFlags_NoNav)) {
    const bool on = *maximized;
    bool hovered = false, held = false;
    if (ImGui::ButtonBehavior(bb, id, &hovered, &held))
      *maximized = !on;
    if (hovered || held)
      win->DrawList->AddRectFilled(
          bb.Min, bb.Max, ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
          st.FrameRounding);
    const ImU32 col = ImGui::GetColorU32(ImGuiCol_Text);
    const ImVec2 c = bb.GetCenter();
    const float r = ImMax(2.0f, sz * 0.27f), t = ImMax(1.0f, sz / 16.0f);
    if (on) {
      // Restore: a square in front, down and to the left, and of the one behind it only the edges
      // the front one leaves showing (nothing is painted over, so a hovered button stays lit).
      const float o = r * 0.45f;
      const ImVec2 f0(c.x - r - o, c.y - r + o), f1(c.x + r - o, c.y + r + o); // front
      const ImVec2 b0(c.x - r + o, c.y - r - o), b1(c.x + r + o, c.y + r - o); // behind
      const ImVec2 behind[] = {ImVec2(b0.x, f0.y), b0, ImVec2(b1.x, b0.y), b1, ImVec2(f1.x, b1.y)};
      win->DrawList->AddPolyline(behind, IM_ARRAYSIZE(behind), col, ImDrawFlags_None, t);
      win->DrawList->AddRect(f0, f1, col, 0.0f, 0, t);
    } else {
      win->DrawList->AddRect(ImVec2(c.x - r, c.y - r), ImVec2(c.x + r, c.y + r), col, 0.0f, 0, t);
    }
  }
  ImGui::PopClipRect();
  g.LastItemData = last;
}

// §5.9 the title of a window whose title bar has the maximize button. ImGui's own title (drawn in
// Begin) leaves room for the close button and the collapse arrow only, so a long one would run
// under the maximize button. Such a window is begun with no visible title ("###<id>"), and this
// draws it where ImGui's RenderWindowTitleBarContents (1.92) would, the same size, aligned and
// clipped the same way, with one more button's room on the right. A title that fits lands on the
// same pixels.
void title_text(const char *title, bool has_close) {
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  if (!win || (win->Flags & ImGuiWindowFlags_NoTitleBar) || !title || !*title)
    return;
  const ImGuiContext &g = *GImGui;
  const ImGuiStyle &st = g.Style;
  const ImRect outer = win->TitleBarRect();
  const ImRect bar(outer.Min.x + win->WindowBorderSize, outer.Min.y,
                   outer.Max.x - win->WindowBorderSize, outer.Max.y);
  const bool has_collapse =
      !(win->Flags & ImGuiWindowFlags_NoCollapse) && st.WindowMenuButtonPosition != ImGuiDir_None;
  const float button = g.FontSize + st.ItemInnerSpacing.x;
  float pad_l = st.FramePadding.x;
  float pad_r = st.FramePadding.x + button; // the maximize button
  if (has_close)
    pad_r += button;
  if (has_collapse && st.WindowMenuButtonPosition == ImGuiDir_Right)
    pad_r += button;
  if (has_collapse && st.WindowMenuButtonPosition == ImGuiDir_Left)
    pad_l += button;
  const ImVec2 text_size = ImGui::CalcTextSize(title, nullptr, true);
  if (pad_l > st.FramePadding.x)
    pad_l += st.ItemInnerSpacing.x;
  pad_r += st.ItemInnerSpacing.x;
  if (st.WindowTitleAlign.x > 0.0f && st.WindowTitleAlign.x < 1.0f) {
    const float centerness = ImSaturate(1.0f - ImFabs(st.WindowTitleAlign.x - 0.5f) * 2.0f);
    const float extend = ImMin(ImMax(pad_l, pad_r), bar.GetWidth() - pad_l - pad_r - text_size.x);
    pad_l = ImMax(pad_l, extend * centerness);
    pad_r = ImMax(pad_r, extend * centerness);
  }
  const ImRect layout(bar.Min.x + pad_l, bar.Min.y, bar.Max.x - pad_r, bar.Max.y);
  const ImRect clip(layout.Min.x, layout.Min.y,
                    ImMin(layout.Max.x + st.ItemInnerSpacing.x, bar.Max.x), layout.Max.y);
  ImGui::PushClipRect(outer.Min, outer.Max, false);
  ImGui::RenderTextClipped(layout.Min, layout.Max, title, nullptr, &text_size, st.WindowTitleAlign,
                           &clip);
  ImGui::PopClipRect();
}

// The title bar buttons say what they do when the pointer rests on one, as other widgets' tooltips
// do (after the style's hover delay): Close, Maximize, Restore.
void title_button_tooltip(const ImGuiWindow *win, bool has_close, const bool *maximize) {
  const ImGuiContext &g = *GImGui;
  if (!win || (win->Flags & ImGuiWindowFlags_NoTitleBar) || g.HoveredId == 0 ||
      g.ActiveId == g.HoveredId || g.HoveredIdTimer < g.Style.HoverDelayNormal)
    return;
  if (has_close && g.HoveredId == ImHashStr("#CLOSE", 0, win->ID))
    fit_tip::show("Close");
  else if (maximize && g.HoveredId == ImHashStr("#MAXIMIZE", 0, win->ID))
    fit_tip::show(*maximize ? "Restore" : "Maximize");
}
} // namespace
#endif

void ImGuiBackend::focus_next_window() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::SetNextWindowFocus(); // applies to the next ImGui::Begin — i.e. the next begin_window
#endif
}

// To the front of the display order after its Begin, and nothing more: ImGui's focus (NavWindow,
// the active field) stays with the window that had it.
void ImGuiBackend::raise_next_window() { m_lift = true; }

// ARIADNE_SHELL_SH20.md 5.4 the main view takes the focus: ImGui's focused window is cleared at the
// next begin_frame, inside ImGui's frame and before any Begin, so no Ariadne window reports it
// until a click (or focus_next_window) gives it to one.
void ImGuiBackend::focus_main_view() { m_focusMain = true; }
void ImGuiBackend::next_window_unfocused() { m_unfocused = true; }

void ImGuiBackend::next_window_behind(const std::vector<std::string> &ids) { m_behind = ids; }

#ifdef CVC_ENABLE_IMGUI
namespace {
// Of the windows drawn as `ids` (begin_window's), the one furthest back in ImGui's display order,
// this frame or the last; null when none is drawn.
ImGuiWindow *furthest_back(const std::vector<std::string> &ids) {
  std::set<ImGuiID> wanted;
  for (const std::string &id : ids) // as begin_window names it: its id hashes from the "###"
    wanted.insert(ImHashStr(("###" + id).c_str()));
  for (ImGuiWindow *w : GImGui->Windows)
    if (wanted.count(w->ID) && (w->Active || w->WasActive))
      return w;
  return nullptr;
}
} // namespace
#endif

bool ImGuiBackend::begin_window(const char *title, const char *id, const ariadne::Size &size,
                                float border, bool *p_open) {
  int pushes = 0;
  bool *const maximize = m_maximize; // §5.9 this window's tree.<id>.maximized, when it may be
  m_maximize = nullptr;
  const bool resizable = m_resizable; // §5.9 `resizable: false`: no edge or corner drag
  m_resizable = true;
  const bool drag_anywhere = m_dragAnywhere; // §5.9 moved from its body too
  m_dragAnywhere = false;
  const bool modal = m_modal; // §5.32 over the shade next_window_modal drew
  m_modal = false;
  const bool lift = m_lift; // raise_next_window
  m_lift = false;
  const bool unfocused = m_unfocused; // SH20 next_window_unfocused
  m_unfocused = false;
  const std::vector<std::string> behind = std::move(m_behind); // next_window_behind
  m_behind.clear();
  // Stable ImGui identity via the "Visible title###stable.id" trick (roadmap §3.3).
  std::string name = title;
  name += "###";
  name += id;
  bool vis = false;
#ifdef CVC_ENABLE_IMGUI
  // Resolve the §3.0.3b size against the main viewport's WORK area (the menu-aware
  // content rect), per axis: px verbatim, percent as a fraction of the work size,
  // auto -> 0 (let ImGui fit). min/max become window size constraints. The work area as built so
  // far this frame, which counts a main menu bar drawn before the windows: the viewport's WorkPos
  // lags a frame, so a document's first frame would put its windows under its menu bar.
  const ImRect work = static_cast<ImGuiViewportP *>(ImGui::GetMainViewport())->GetBuildWorkRect();
  const ImVec2 avail = work.GetSize();
  const float gap = ui_px(kFlowGap), fitFloor = ui_px(kFitFloor);
  auto px = [](const ariadne::Extent &e, float parent) -> float {
    if (e.unit == ariadne::Unit::Px)
      return ui_px(e.value);
    if (e.unit == ariadne::Unit::Percent)
      return parent * e.value / 100.0f;
    return 0.0f; // Auto
  };
  // A window with no authored size fits its widgets every frame, so it grows and shrinks with what
  // it shows, up to the viewport's edge, past which it scrolls. One with a size keeps it (the user
  // may resize it) and scrolls, both ways, when its widgets need more.
  const bool fits = !size.w.is_set() && !size.h.is_set() && !m_userSized.count(id);
  // After reset_layout() a window's first draw is a new document's: ImGui's window of the same id
  // (the last document's) counts as none, so the authored place and size apply again.
  const bool relaid = m_relayout && m_relaid.insert(id).second;
  ImGuiWindow *const existing = relaid ? nullptr : ImGui::FindWindowByName(name.c_str());
  const ImGuiCond once = relaid ? ImGuiCond_Always : ImGuiCond_FirstUseEver;
  const ariadne::WindowGeom seedGeom = m_pendingSeed; // read below, then consumed
  const bool hadSeed = m_haveSeed;
  if (relaid)
    ImGui::SetNextWindowCollapsed(false, ImGuiCond_Always);
  // §11.4: seed the window from a persisted tree.<id>.geometry when the core supplied one. A FREE
  // window uses ImGuiCond_FirstUseEver (apply-once: the seed takes only on the window's first
  // appearance — a genuinely new window, or one whose imgui.ini state was cleared — and the user's
  // drag then owns it; the core re-passes the seed each frame, harmless under FirstUseEver, §16.2).
  // A seeded size wins over the authored size below (skip that seeding when a seed carries a size).
  // A fitting window takes no size from it: the size the core persisted after the window's first,
  // still unmeasured frame would otherwise stop the fit and leave the window a few pixels square.
  // An authored `pos:` is in the work area, below a main menu bar; a persisted one is ImGui's own.
  const bool seededPos = m_haveSeed && m_pendingSeed.has_pos;
  const bool seededSize = m_haveSeed && m_pendingSeed.has_size && !fits;
  // A window opens inside the view, which on a phone is narrower than most documents were laid out
  // for: no larger than the work area, and placed so that all of it shows (a window that fits its
  // content, not yet measured, so that its smallest fit does, and again the next frame, measured).
  // The user may drag it anywhere after. One moved in keeps heading for where it would have been
  // (m_home), so a view that grows again returns it; a window that showed in full when the view
  // gets smaller moves in too (below).
  ImVec2 openSize(0.0f, 0.0f); // 0 on an axis: fit it
  if (seededSize)
    openSize = ImVec2(ui_px(m_pendingSeed.w), ui_px(m_pendingSeed.h));
  else if (!fits)
    openSize = ImVec2(px(size.w, avail.x), px(size.h, avail.y));
  const ImVec2 homeSize = openSize.x > 0.0f && openSize.y > 0.0f ? openSize : ImVec2(0.0f, 0.0f);
  const bool tooBig = openSize.x > avail.x || openSize.y > avail.y;
  openSize = ImMin(openSize, avail);
  if (m_haveSeed) {
    if (m_pendingSeed.has_pos) {
      const ImVec2 origin = m_pendingSeed.authored ? work.Min : ImVec2(0.0f, 0.0f);
      const ImVec2 shows(openSize.x > 0.0f ? openSize.x : ImMin(fitFloor, avail.x),
                         openSize.y > 0.0f ? openSize.y : ImMin(fitFloor, avail.y));
      const ImVec2 at = origin + ImVec2(ui_px(m_pendingSeed.x), ui_px(m_pendingSeed.y));
      ImVec2 in = ImMax(work.Min, ImMin(at, work.Max - shows));
      // On a phone, a document laid out for a wider screen would have all its windows moved in
      // onto the same few hundred pixels, one over another. There a window whose authored place or
      // size does not fit opens collapsed instead, its title bar under those of the others that
      // did, from the top of the view: a list to open one at a time. Expanded, it opens from its
      // title down, as wide as the view and no taller than the room below.
      const bool stack = !existing && m_pendingSeed.authored && phone_view() &&
                         (tooBig || in.x != at.x || in.y != at.y);
      if (stack) {
        const float title = ImGui::GetFrameHeight();
        in = ImVec2(work.Min.x,
                    ImMin(work.Min.y + static_cast<float>(m_stacked) * title, work.Max.y - title));
        ++m_stacked;
        ImGui::SetNextWindowCollapsed(true, once);
        if (!fits)
          openSize = ImVec2(avail.x, ImMin(openSize.y, work.Max.y - in.y));
      }
      ImGui::SetNextWindowPos(in, once);
      if (fits && !existing && !stack)
        m_placedUnmeasured.insert(id);
      // Where it opens: moved in or cut down to fit, or not yet measured, it keeps its home. One
      // stacked on a phone does not: its place is in the list, and a home would draw it back out.
      if (!existing) {
        m_home.erase(id);
        if (!stack && (fits || in.x != at.x || in.y != at.y || homeSize.x > openSize.x ||
                       homeSize.y > openSize.y))
          m_home[id] = Home{at.x, at.y, homeSize.x, homeSize.y, in.x, in.y, openSize.x, openSize.y};
      }
    }
    m_haveSeed = false;
  }
  if (seededSize || !fits)
    ImGui::SetNextWindowSize(openSize, once);

  // A new window with no place of its own joins the flow down the left of the viewport (m_flow)
  // until it has its place: once ImGui has measured it (its second frame), it is put where no
  // other window stands and leaves the flow. From then on it stays where it is, as any other
  // window does: a window moved, grown or opened over it covers it. One the user drags before
  // then leaves the flow at once.
  if (ImGui::GetFrameCount() != m_flowFrame) {
    m_flowFrame = ImGui::GetFrameCount();
    m_flowX = work.Min.x + gap;
    m_flowY = work.Min.y + gap;
    m_flowColumnW = 0.0f;
    m_flowObstacles.clear();
    // The first frame of a new document has nothing in its way: what was drawn last frame was
    // the last document's.
    const bool fresh = m_resetFrame == ImGui::GetFrameCount();
    std::unordered_set<ImGuiID> flowing;
    for (const auto &kv : m_flow)
      flowing.insert(kv.second.window);
    for (const ImGuiWindow *w : GImGui->Windows) {
      if (fresh || !w->WasActive || w->Hidden || w->IsFallbackWindow ||
          (w->Flags &
           (ImGuiWindowFlags_ChildWindow | ImGuiWindowFlags_Popup | ImGuiWindowFlags_Tooltip)))
        continue;
      // ImGui's own windows ("##MainMenuBar", Ctrl+Tab's "##NavWindowingOverlay") are not in
      // the way; a window with no title is "###<id>".
      if (std::strncmp(w->Name, "##", 2) == 0 && std::strncmp(w->Name, "###", 3) != 0)
        continue;
      if (flowing.count(w->ID))
        continue; // a flowing window: the flow places it
      m_flowObstacles.push_back(
          FlowRect{w->Pos.x, w->Pos.y, w->Pos.x + w->Size.x, w->Pos.y + w->Size.y});
    }
  }
  auto spot = m_flow.find(id);
  if (!existing && !seededPos && !modal) // §5.32 a modal one opens in the middle instead (below)
    spot = m_flow.emplace(id, FlowSpot{}).first;
  else if (spot != m_flow.end() && existing &&
           (existing->Pos.x != spot->second.x || existing->Pos.y != spot->second.y)) {
    m_flow.erase(spot);
    spot = m_flow.end();
  }
  ImVec2 at = existing ? existing->Pos : work.Min + ImVec2(ui_px(60.0f), ui_px(60.0f));
  if (existing && m_placedUnmeasured.erase(id)) {
    const ImVec2 want = ImMin(ImGui::CalcWindowNextAutoFitSize(existing), avail);
    const ImVec2 in = ImMax(work.Min, ImMin(existing->Pos, work.Max - want));
    if (in.x != at.x || in.y != at.y) {
      ImGui::SetNextWindowPos(in, ImGuiCond_Always);
      at = in;
    }
  }
  // A window still in the flow is placed below; the others keep inside the view.
  if (existing && spot == m_flow.end()) {
    auto home = m_home.find(id);
    // The view got smaller since this window was last drawn (a browser window made smaller, a
    // phone turned on its side, fullscreen left): a window that showed in full there makes where
    // it stands its home, and moves in. One the user left partly outside stays where it is.
    if (auto last = m_lastView.find(id); home == m_home.end() && last != m_lastView.end()) {
      const ImRect was(last->second.x0, last->second.y0, last->second.x1, last->second.y1);
      const ImRect shown(existing->Pos, existing->Pos + existing->Size); // collapsed: title bar
      ImRect wasRoom = was;
      wasRoom.Expand(1.0f); // a window moved in to the very edge
      if ((work.Min.x > was.Min.x || work.Min.y > was.Min.y || work.Max.x < was.Max.x ||
           work.Max.y < was.Max.y) &&
          wasRoom.Contains(shown) && !work.Contains(shown)) {
        const ImVec2 sz = fits ? ImVec2(0.0f, 0.0f) : existing->SizeFull;
        home = m_home
                   .emplace(id, Home{existing->Pos.x, existing->Pos.y, sz.x, sz.y, existing->Pos.x,
                                     existing->Pos.y, existing->SizeFull.x, existing->SizeFull.y})
                   .first;
      }
    }
    // A window with a home heads for it, as far as the view allows: in when the view gets
    // smaller, back out when it grows, until it is home. Moved or resized by the user since it
    // was put there, it stays where they put it.
    if (home != m_home.end()) {
      Home &h = home->second;
      const bool sized = h.w > 0.0f && h.h > 0.0f;
      const auto off = [](float a, float b) { return std::fabs(a - b) > 0.5f; };
      if (off(existing->Pos.x, h.placedX) || off(existing->Pos.y, h.placedY) ||
          (sized &&
           (off(existing->SizeFull.x, h.placedW) || off(existing->SizeFull.y, h.placedH)))) {
        m_home.erase(home);
      } else {
        const ImVec2 full = sized ? ImMin(ImVec2(h.w, h.h), avail) : existing->SizeFull;
        const ImVec2 want = existing->Collapsed ? ImMin(existing->Size, avail)
                            : sized             ? full
                                    : ImMin(ImGui::CalcWindowNextAutoFitSize(existing), avail);
        const ImVec2 to = ImMax(work.Min, ImMin(ImVec2(h.x, h.y), work.Max - want));
        if (sized && (full.x != existing->SizeFull.x || full.y != existing->SizeFull.y))
          ImGui::SetNextWindowSize(full, ImGuiCond_Always);
        if (to.x != existing->Pos.x || to.y != existing->Pos.y)
          ImGui::SetNextWindowPos(to, ImGuiCond_Always);
        at = to;
        h.placedX = to.x;
        h.placedY = to.y;
        h.placedW = full.x;
        h.placedH = full.y;
        if (to.x == h.x && to.y == h.y && (!sized || (full.x == h.w && full.y == h.h)))
          m_home.erase(home); // home again
      }
    }
  }
  m_lastView[id] = FlowRect{work.Min.x, work.Min.y, work.Max.x, work.Max.y};
  if (spot != m_flow.end()) {
    // The room it wants: all its widgets, for a window that fits them; else its size. (Nothing
    // yet for a window not drawn before -- the next frame places it again, measured.)
    const ImVec2 want = !existing                      ? ImVec2(0.0f, 0.0f)
                        : fits && !existing->Collapsed ? ImGui::CalcWindowNextAutoFitSize(existing)
                                                       : existing->Size;
    const float top = work.Min.y + gap, bottom = work.Max.y;
    const float left = work.Min.x + gap, right = work.Max.x;
    const auto new_column = [&] {
      m_flowX += ImMax(m_flowColumnW, want.x) + gap;
      m_flowY = top;
      m_flowColumnW = 0.0f;
    };
    if (m_flowY > top && m_flowY + want.y > bottom) // it would run off the bottom: a new column
      new_column();
    // Below any window it would cover (a bounded walk: a crowded screen ends in an overlap).
    for (int tries = 0; tries < 16 && m_flowX < right; ++tries) {
      const ImRect r(m_flowX, m_flowY, m_flowX + ImMax(want.x, 1.0f),
                     m_flowY + ImMax(want.y, 1.0f));
      const FlowRect *hit = nullptr;
      for (const FlowRect &o : m_flowObstacles)
        if (r.Overlaps(ImRect(o.x0, o.y0, o.x1, o.y1)))
          hit = &o;
      if (!hit)
        break;
      m_flowY = hit->y1 + gap;
      if (m_flowY + want.y > bottom)
        new_column();
    }
    // Never past the right edge: a column that would start beyond it overlaps the last instead.
    at = ImTrunc(ImVec2(ImMax(left, ImMin(m_flowX, right - want.x - gap)), m_flowY));
    ImGui::SetNextWindowPos(at, ImGuiCond_Always);
    m_flowY = at.y + ImMin(want.y, ImMax(bottom - at.y, fitFloor)) + gap;
    m_flowColumnW = ImMax(m_flowColumnW, want.x);
    // Measured, this is its place: it leaves the flow, and no window opened, moved or resized
    // later moves it. Not yet, it is placed again next frame, measured.
    if (existing)
      m_flow.erase(spot);
    else
      spot->second = FlowSpot{at.x, at.y, ImHashStr(name.c_str())};
  }

  ImVec2 mn(size.min_w.is_set() ? px(size.min_w, avail.x) : 0.0f,
            size.min_h.is_set() ? px(size.min_h, avail.y) : 0.0f);
  ImVec2 mx(size.max_w.is_set() ? px(size.max_w, avail.x) : FLT_MAX,
            size.max_h.is_set() ? px(size.max_h, avail.y) : FLT_MAX);
  if (fits) { // no further than the viewport's far edges from where the window stands
    mx.x = ImMin(mx.x, ImMax(work.Max.x - at.x, fitFloor));
    mx.y = ImMin(mx.y, ImMax(work.Max.y - at.y, fitFloor));
  }
  // §5.9 maximized: the window fills the work area (under a main menu bar); the place and size it
  // had before come back when it is no longer. As in a desktop's window manager:
  // - a double click on its title bar maximizes it, or puts it back (in place of ImGui's collapse
  //   on a double click, for a window that may be maximized; on a phone a double tap still
  //   collapses, §5.14);
  // - dragged by its title bar past the drag threshold it is no longer maximized, and comes back
  //   to its size under the pointer, held where along its title bar it was grabbed;
  // - resized by an edge or a corner it is no longer maximized either, and that size is its own
  //   (below, after Begin), so a later maximize goes back to it.
  ImGuiContext &g = *GImGui;
  if (maximize && existing && !phone_view() && !(existing->Flags & ImGuiWindowFlags_NoTitleBar) &&
      g.IO.MouseClickedCount[0] == 2 && g.HoveredWindow == existing &&
      g.HoveredIdPreviousFrame == 0 && g.ActiveId == 0 &&
      ImGui::GetKeyOwner(ImGuiKey_MouseLeft) == ImGuiKeyOwner_NoOwner &&
      existing->TitleBarRect().Contains(g.IO.MousePos)) {
    *maximize = !*maximize;
    ImGui::SetKeyOwner(ImGuiKey_MouseLeft, existing->MoveId); // so ImGui doesn't also collapse it
  }
  // Held by the title bar (or anywhere in a `drag_anywhere:` window, whose body moves it too):
  // where it was grabbed, from the window's corner as it was then (ImGui has already moved the
  // window by the drag, this frame, before Begin puts it back).
  const bool held_by_title = maximize && *maximize && existing && g.MovingWindow &&
                             g.MovingWindow->RootWindow == existing &&
                             !(existing->Flags & ImGuiWindowFlags_NoTitleBar) &&
                             g.ActiveIdClickOffset.y >= 0.0f &&
                             (drag_anywhere || g.ActiveIdClickOffset.y < existing->TitleBarHeight);
  if (held_by_title && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
    *maximize = false;
    ImVec2 normal = existing->SizeFull;
    bool sized = false;
    if (auto back = m_unmaximized.find(id); back != m_unmaximized.end() && back->second.sized) {
      normal = ImVec2(back->second.w, back->second.h);
      sized = true;
    } else if (fits) {
      normal = ImMin(ImGui::CalcWindowNextAutoFitSize(existing), avail);
    }
    m_unmaximized.erase(id);
    const float along = existing->SizeFull.x > 0.0f
                            ? g.ActiveIdClickOffset.x / existing->SizeFull.x
                            : 0.5f; // where along the title bar it was grabbed
    g.ActiveIdClickOffset.x = ImTrunc(along * normal.x);
    ImGui::SetNextWindowPos(g.IO.MousePos - g.ActiveIdClickOffset, ImGuiCond_Always);
    if (sized)
      ImGui::SetNextWindowSize(normal, ImGuiCond_Always);
  }
  const bool maximized = maximize && *maximize;
  if (maximized) {
    if (!m_unmaximized.count(id)) {
      // An authored size, for a window maximized before it was ever drawn at one.
      const ImVec2 authored(fits ? 0.0f : px(size.w, avail.x), fits ? 0.0f : px(size.h, avail.y));
      Unmaximized u;
      u.sized = authored.x > 0.0f && authored.y > 0.0f;
      u.w = authored.x;
      u.h = authored.y;
      if (existing) {
        u = Unmaximized{existing->Pos.x, existing->Pos.y, existing->SizeFull.x,
                        existing->SizeFull.y, !fits};
      } else if (hadSeed && seedGeom.has_pos) { // maximized from the start: what is persisted
        const ImVec2 origin = seedGeom.authored ? work.Min : ImVec2(0.0f, 0.0f);
        u.x = origin.x + ui_px(seedGeom.x);
        u.y = origin.y + ui_px(seedGeom.y);
        if (seedGeom.has_size && !fits) {
          u.sized = true;
          u.w = ui_px(seedGeom.w);
          u.h = ui_px(seedGeom.h);
        }
      } else {
        u.x = work.Min.x + gap;
        u.y = work.Min.y + gap;
      }
      m_unmaximized[id] = u;
    }
    ImGui::SetNextWindowPos(work.Min, ImGuiCond_Always);
    ImGui::SetNextWindowSize(work.GetSize(), ImGuiCond_Always);
  } else if (auto back = m_unmaximized.find(id); back != m_unmaximized.end()) {
    ImGui::SetNextWindowPos(ImVec2(back->second.x, back->second.y), ImGuiCond_Always);
    if (back->second.sized)
      ImGui::SetNextWindowSize(ImVec2(back->second.w, back->second.h), ImGuiCond_Always);
    m_unmaximized.erase(back);
  }
  if (!maximized && (fits || size.min_w.is_set() || size.min_h.is_set() || size.max_w.is_set() ||
                     size.max_h.is_set()))
    ImGui::SetNextWindowSizeConstraints(mn, mx);
  if (border >= 0.0f) {
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, border);
    ++pushes;
  }
  // A maximized window may still be moved and resized: either is the user taking it out of the
  // maximized state (above, and after Begin).
  const ImGuiWindowFlags flags = ImGuiWindowFlags_HorizontalScrollbar |
                                 (!maximized && fits ? ImGuiWindowFlags_AlwaysAutoResize : 0) |
                                 (resizable ? 0 : ImGuiWindowFlags_NoResize) |
                                 (unfocused ? ImGuiWindowFlags_NoFocusOnAppearing : 0);
  // §5.8 a drag of a fitting window's edge or corner (fit_grips), going on: the size the pointer
  // gives it. Begun on a frame the window still fitted, it is the user's size from the next.
  if (m_fitDrag.grip != 0 && m_fitDrag.window == id) {
    if (ImGui::GetActiveID() != m_fitDrag.grip) {
      m_fitDrag = FitDrag{};
    } else if (m_userSized.count(id)) {
      const ImVec2 d = g.IO.MousePos - ImVec2(m_fitDrag.x0, m_fitDrag.y0);
      ImGui::SetNextWindowSize(
          ImMax(ImVec2(m_fitDrag.w0 + d.x * m_fitDrag.ax, m_fitDrag.h0 + d.y * m_fitDrag.ay),
                g.Style.WindowMinSize),
          ImGuiCond_Always);
    } // else held, not moved yet: it still fits
  }
  // §5.32 a new modal window with no place of its own opens in the middle of the view, and one
  // whose shade took the keyboard (a click on it) gets it back.
  if (modal && !existing && !seededPos && !maximized)
    ImGui::SetNextWindowPos(work.GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
  if (modal && g.NavWindow && std::strcmp(g.NavWindow->Name, kModalShade) == 0)
    ImGui::SetNextWindowFocus();
  // With a maximize button the title is drawn after Begin, short of that button (title_text): the
  // window is begun as "###<id>", which is the same ImGui window (its id hashes from the "###").
  const bool own_title = maximize != nullptr && *title;
  // Where its bottom-right corner was before Begin, which may fit or resize it (below).
  const ImVec2 far_before = existing ? existing->Pos + existing->Size : ImVec2(-FLT_MAX, -FLT_MAX);
  vis = ImGui::Begin(own_title ? (std::string("###") + id).c_str() : name.c_str(), p_open, flags);
  if (!maximized && resizable && !phone_view() && !ImGui::IsWindowCollapsed() &&
      (fits || (m_fitDrag.grip != 0 && m_fitDrag.window == id)))
    fit_grips(id);
  // A window the user sized whose bottom-right corner they double-click, where ImGui's own grip
  // fits it once (inside Begin, so the corner is where it was before): it fits its content again
  // from now on.
  if (!fits && m_userSized.count(id) && g.IO.MouseClicked[0] && g.IO.MouseClickedCount[0] == 2) {
    const ImGuiWindow *win = ImGui::GetCurrentWindow();
    const float c =
        IM_TRUNC(ImMax(g.FontSize * 1.10f, win->WindowRounding + 1.0f + g.FontSize * 0.2f));
    const ImRect grip(far_before - ImVec2(c, c), far_before + ImVec2(4.0f, 4.0f));
    if (g.HoveredWindow == win && grip.Contains(g.IO.MousePos))
      m_userSized.erase(id);
  }
  // §5.9 a window moves by its title bar (ImGuiOverlay sets io.ConfigWindowsMoveFromTitleBarOnly),
  // a `drag_anywhere:` one from its body too: ImGui keeps that per window, reset by each Begin.
  if (drag_anywhere)
    ui::DragWindowAnywhere();
  if (modal || lift) // over the shade, and over every window drawn before it
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
  else if (ImGuiWindow *const over = behind.empty() ? nullptr : furthest_back(behind))
    ImGui::BringWindowToDisplayBehind(ImGui::GetCurrentWindow(), over);
  if (maximized) {
    // Begin put it at the work area's place and size, and then applied the user's drag of an edge
    // or a corner: one that leaves it elsewhere is no longer maximized, at the size it was given.
    const ImGuiWindow *win = ImGui::GetCurrentWindow();
    const ImVec2 full = work.GetSize();
    const auto off = [](float a, float b) { return std::fabs(a - b) > 0.5f; };
    if (off(win->Pos.x, work.Min.x) || off(win->Pos.y, work.Min.y) ||
        off(win->SizeFull.x, full.x) || off(win->SizeFull.y, full.y)) {
      *maximize = false;
      m_unmaximized.erase(id);
    }
  }
  if (own_title) {
    // The window's name stays "title###id", as ImGui's Ctrl+Tab list shows it (Begin sets it to the
    // name it was given, "###id", while that list is up, and on a window's first frame).
    ImGuiWindow *win = ImGui::GetCurrentWindow();
    if (std::strcmp(win->Name, name.c_str()) != 0) {
      size_t len = static_cast<size_t>(win->NameBufLen);
      win->Name = ImStrdupcpy(win->Name, &len, name.c_str());
      win->NameBufLen = static_cast<int>(len);
    }
    title_text(title, p_open != nullptr);
  }
  if (maximize)
    maximize_button(maximize, p_open != nullptr);
  title_button_tooltip(ImGui::GetCurrentWindow(), p_open != nullptr, maximize);
#else
  (void)size;
  (void)border;
  (void)maximize;
  (void)resizable;
  (void)drag_anywhere;
  (void)lift;
  m_haveSeed = false; // consume the seed even in the inert (no-ImGui) build
  vis = ui::Begin(name.c_str(), p_open);
#endif
  m_windowStylePushes.push_back(pushes);
  // §11.4: snapshot this window's current geometry for the core to persist. Position is always
  // valid; size only when NOT collapsed (a collapsed window reports just its title-bar height,
  // which must not clobber the persisted content size — the core back-fills the size from the
  // seed). A build without ImGui reports nothing (has_pos/has_size stay false). In logical px
  // (ui_px), as the seed is.
  m_lastWindowGeom = ariadne::WindowGeom{};
  m_windowFocused = m_windowHovered = false;
#ifdef CVC_ENABLE_IMGUI
  // ARIADNE_SHELL.md 4.6 whether it has the keyboard focus, and the pointer, a child of it too.
  m_windowFocused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
  m_windowHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows);
  const float unit = ui_px(1.0f);
  const ImVec2 wp = ImGui::GetWindowPos();
  m_lastWindowGeom.has_pos = true;
  m_lastWindowGeom.x = wp.x / unit;
  m_lastWindowGeom.y = wp.y / unit;
  if (!ImGui::IsWindowCollapsed()) {
    const ImVec2 ws = ImGui::GetWindowSize();
    m_lastWindowGeom.has_size = true;
    m_lastWindowGeom.w = ws.x / unit;
    m_lastWindowGeom.h = ws.y / unit;
  }
#endif
  return vis;
}

// §5.8 a window that fits its content is resized as any other is, from its right edge, its bottom
// edge or its bottom-right corner, and the size the user leaves it at is theirs: it no longer fits
// (m_userSized), as under FTXUI and tvision. A double click on the corner fits it again. ImGui
// gives an AlwaysAutoResize window no resize of its own, so these grips are the backend's, inside
// the window's edge (a window that fits has no hover padding outside it). The corner is drawn while
// the pointer is on it, as ImGui draws its own.
void ImGuiBackend::fit_grips(const std::string &id) {
#ifdef CVC_ENABLE_IMGUI
  ImGuiContext &g = *GImGui;
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  const ImRect r = win->Rect();
  const float corner =
      IM_TRUNC(ImMax(g.FontSize * 1.10f, win->WindowRounding + 1.0f + g.FontSize * 0.2f));
  const float edge = ImMax(4.0f, win->WindowBorderSize + 3.0f);
  const float top = r.Min.y + win->TitleBarHeight;
  struct Grip {
    ImRect rect;
    const char *name;
    ImGuiMouseCursor cursor;
    float ax, ay;
  };
  const Grip grips[] = {
      {ImRect(r.Max - ImVec2(corner, corner), r.Max), "#fitgrip.corner",
       ImGuiMouseCursor_ResizeNWSE, 1.0f, 1.0f},
      {ImRect(ImVec2(r.Max.x - edge, top), ImVec2(r.Max.x, r.Max.y - corner)), "#fitgrip.right",
       ImGuiMouseCursor_ResizeEW, 1.0f, 0.0f},
      {ImRect(ImVec2(r.Min.x, r.Max.y - edge), ImVec2(r.Max.x - corner, r.Max.y)),
       "#fitgrip.bottom", ImGuiMouseCursor_ResizeNS, 0.0f, 1.0f},
  };
  ImGui::PushClipRect(r.Min, r.Max, false);
  for (const Grip &gr : grips) {
    if (gr.rect.GetWidth() <= 0.0f || gr.rect.GetHeight() <= 0.0f)
      continue;
    const ImGuiID gid = win->GetID(gr.name);
    ImGui::KeepAliveID(gid);
    bool hovered = false, held = false;
    const bool pressed = ImGui::ButtonBehavior(
        gr.rect, gid, &hovered, &held,
        ImGuiButtonFlags_FlattenChildren | ImGuiButtonFlags_NoNavFocus |
            ImGuiButtonFlags_PressedOnClick | ImGuiButtonFlags_PressedOnDoubleClick);
    if (hovered || held)
      ImGui::SetMouseCursor(gr.cursor);
    if (pressed && g.IO.MouseClickedCount[0] == 2) { // fit it again
      m_userSized.erase(id);
      m_fitDrag = FitDrag{};
      ImGui::ClearActiveID();
      continue;
    }
    if (held && m_fitDrag.grip != gid) // pressed: a drag may begin
      m_fitDrag =
          FitDrag{gid,   id,   win->SizeFull.x, win->SizeFull.y, g.IO.MousePos.x, g.IO.MousePos.y,
                  gr.ax, gr.ay};
    // Moved while held: the size is the user's from now (a press with no drag changes nothing).
    if (held && m_fitDrag.grip == gid &&
        (g.IO.MousePos.x != m_fitDrag.x0 || g.IO.MousePos.y != m_fitDrag.y0))
      m_userSized.insert(id);
    if (gr.ax > 0.0f && gr.ay > 0.0f && (hovered || held)) {
      const float b = win->WindowBorderSize;
      win->DrawList->PathLineTo(ImVec2(r.Max.x - b, r.Max.y - corner));
      win->DrawList->PathLineTo(ImVec2(r.Max.x - corner, r.Max.y - b));
      win->DrawList->PathLineTo(ImVec2(r.Max.x - b, r.Max.y - b));
      win->DrawList->PathFillConvex(
          ImGui::GetColorU32(held ? ImGuiCol_ResizeGripActive : ImGuiCol_ResizeGripHovered));
    }
  }
  ImGui::PopClipRect();
#else
  (void)id;
#endif
}

void ImGuiBackend::reset_layout() {
  m_userSized.clear();
  m_fitDrag = FitDrag{};
  m_flow.clear();
  m_placedUnmeasured.clear();
  m_lastView.clear();
  m_home.clear();
  m_stacked = 0;
  m_relaid.clear();
  m_relaidGrids.clear();
  m_relayout = true;
  m_resetFrame = ImGui::GetFrameCount();
}

void ImGuiBackend::seed_window_geometry(const ariadne::WindowGeom &g) {
  m_pendingSeed = g;
  m_haveSeed = true;
}

ariadne::WindowGeom ImGuiBackend::window_geometry() const { return m_lastWindowGeom; }

void ImGuiBackend::end_window() {
#ifdef CVC_ENABLE_IMGUI
  // A text view of height 0 fills the window less what follows it: what that is, for next frame.
  if (m_lastTextView && m_lastTextViewWindow == ImGui::GetCurrentWindow())
    m_lastTextView->below = ImMax(0.0f, ImGui::GetCursorPosY() - m_lastTextView->end_y);
  // And a table that fills it (Layout::fill), the same way.
  if (m_lastFillTable && m_lastFillWindow == ImGui::GetCurrentWindow())
    if (const auto ft = m_fillTables.find(m_lastFillTable); ft != m_fillTables.end())
      ft->second.below = ImMax(0.0f, ImGui::GetCursorPosY() - ft->second.end_y);
#endif
  m_lastTextView.reset();
  m_lastTextViewWindow = nullptr;
  m_lastFillTable = 0;
  m_lastFillWindow = nullptr;
  ui::End(); // unconditional per ImGui's contract
  if (!m_windowStylePushes.empty()) {
    const int n = m_windowStylePushes.back();
    m_windowStylePushes.pop_back();
#ifdef CVC_ENABLE_IMGUI
    if (n)
      ImGui::PopStyleVar(n);
#else
    (void)n;
#endif
  }
}

bool ImGuiBackend::begin_grid(const ariadne::Layout &layout, const char *id) {
#ifdef CVC_ENABLE_IMGUI
  const bool haveTrackSeed = m_haveTracks; // §11.4: consumed by this grid whatever its mode
  const bool haveColumnSeed = m_haveColumns;
  m_haveTracks = m_haveColumns = false;
  GridState gs;
  gs.cols = layout.col_widths.empty() ? 1 : static_cast<int>(layout.col_widths.size());
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  const float availH = avail.y > 0.0f ? avail.y : ImGui::GetMainViewport()->WorkSize.y;
  const float availW = avail.x > 0.0f ? avail.x : ImGui::GetMainViewport()->WorkSize.x;
  for (const ariadne::Track &t : layout.row_heights)
    gs.row_px.push_back(resolve_track(t, availH));

  // Resizable rows → a vertical split-pane stack with draggable seams (§3.0.3b).
  // Pane heights persist across frames in ImGui window storage, seeded from the
  // row tracks (cross-reload persistence to tree.<id> is the §11.4 follow-up).
  // After reset_layout() a grid's first draw is a new document's: its authored sizes, not the
  // ones the last document's grid of the same id was dragged to.
  const bool relaid = m_relayout && m_relaidGrids.insert(id ? id : "").second;
  if (layout.is_row_split()) {
    gs.split = true;
    gs.split_long_axis = availW;
    ImGuiStorage *store = ImGui::GetStateStorage();
    const std::string base = std::string("cvcg.split.") + (id ? id : "");
    for (std::size_t i = 0; i < gs.row_px.size(); ++i) {
      const ImGuiID key = ImHashStr((base + "." + std::to_string(i)).c_str(), 0, kCacheSalt);
      // §11.4: a persisted track size (seed_grid_tracks) is the pane's create-time default, so it
      // wins when the ImGui-storage slot is (re)created after a reload; a live slot keeps the
      // user's drag (GetFloatRef ignores the default when the slot exists — apply-once). No / short
      // seed → the authored row track (or an 80px floor).
      float def = gs.row_px[i] > 0.0f ? gs.row_px[i] : ui_px(80.0f);
      if (haveTrackSeed && i < m_pendingTracks.size() && m_pendingTracks[i] > 0.0f)
        def = ui_px(m_pendingTracks[i]);
      if (relaid)
        store->SetFloat(key, def);
      else
        store->GetFloatRef(key, def); // create/seed the slot apply-once; the returned pointer is
                                      // NOT cached (a later iteration's insert can realloc the
                                      // storage) — we keep only the key and re-resolve it below at
                                      // use time.
      gs.pane_keys.push_back(key);
    }
    m_grids.push_back(std::move(gs));
    return true; // the panes themselves open in grid_next_cell
  }

  // A horizontal row with no col_widths: its cells side by side, one per child, as FTXUI lays it
  // out. A table needs its column count before the first cell, which only the walk knows, so the
  // cells flow on one line instead (each a group, so a cell's widgets stack inside it). Borders and
  // resizable seams need columns: such a row keeps the table, one column per col_widths entry.
  if (layout.kind == ariadne::LayoutKind::Horizontal && layout.col_widths.empty() &&
      !layout.resizable && layout.borders == ariadne::BorderShow::Off) {
    gs.flow = true;
    // Its cells flow: one that would run past the line's room (a phone's narrow window) goes to
    // the next line, as words in a paragraph. A cell's width is known once it is drawn, so the
    // row decides from the width each cell had last frame, kept under the row's id.
    gs.flow_key = ImGui::GetID(id && *id ? id : "##cvcflow");
    gs.flow_left = ImGui::GetCursorScreenPos().x;
    gs.flow_right = gs.flow_left + line_room();
    m_grids.push_back(std::move(gs));
    return true;
  }

  // Table mode: columns sized by col_widths, optional per-row min-heights.
  ImGuiTableFlags flags = ImGuiTableFlags_SizingStretchProp;
  if (layout.resizable)
    flags |= ImGuiTableFlags_Resizable; // native column drag-resize (§3.0.3b)
  switch (layout.borders) {
  case ariadne::BorderShow::Inner:
    flags |= ImGuiTableFlags_BordersInner;
    break;
  case ariadne::BorderShow::Outer:
    flags |= ImGuiTableFlags_BordersOuter;
    break;
  case ariadne::BorderShow::All:
    flags |= ImGuiTableFlags_Borders;
    break;
  default:
    break;
  }
  if (layout.has_border_color) {
    const ImVec4 c(layout.border_color[0], layout.border_color[1], layout.border_color[2],
                   layout.border_color[3]);
    ImGui::PushStyleColor(ImGuiCol_TableBorderLight, c);
    ImGui::PushStyleColor(ImGuiCol_TableBorderStrong, c);
    gs.color_pushes = 2;
  }
  std::string tid = "###grid.";
  tid += (id ? id : "");
  if (relaid) // its columns' widths again from TableSetupColumn below
    if (ImGuiTable *old = ImGui::TableFindByID(ImGui::GetID(tid.c_str())))
      ImGui::TableResetSettings(old);
  // Layout::fill (a type: table's fill:): the table takes the rest of its window. Across, its px
  // columns stretch from their least widths in proportion to them (a table with "N%" columns
  // leaves the spare width to those, as always): in a window that fits its content they are given
  // just those widths, so the window fits them as it fits fixed ones, and a window with a width of
  // its own shares the rest out. Down, in a window with a height of its own, the rows' area runs
  // to what the window drew after the table last frame, as a text view's height 0 does, and the
  // rows that fit are reported (grid_fit_rows). A window that fits its content has no more room.
  FillTable *ft = nullptr;
  ImVec2 outer(0.0f, 0.0f);
  if (layout.fill) {
    const ImGuiID key = ImGui::GetID(tid.c_str());
    ft = &m_fillTables[key];
    if (relaid || ft->least.size() != static_cast<std::size_t>(gs.cols)) {
      *ft = FillTable{};
      ft->least.assign(static_cast<std::size_t>(gs.cols), 0.0f);
      ft->drawn.assign(static_cast<std::size_t>(gs.cols), 0.0f);
      for (int i = 0; i < gs.cols && i < static_cast<int>(layout.col_widths.size()); ++i)
        if (layout.col_widths[static_cast<std::size_t>(i)].unit == ariadne::Unit::Px)
          ft->least[static_cast<std::size_t>(i)] =
              layout.resizable && haveColumnSeed && i < static_cast<int>(m_pendingColumns.size()) &&
                      m_pendingColumns[static_cast<std::size_t>(i)] > 0.0f
                  ? m_pendingColumns[static_cast<std::size_t>(i)]
                  : layout.col_widths[static_cast<std::size_t>(i)].value;
    }
    gs.fill = true;
    gs.fill_key = key;
    gs.fill_w =
        std::none_of(layout.col_widths.begin(), layout.col_widths.end(),
                     [](const ariadne::Track &t) { return t.unit == ariadne::Unit::Percent; });
    const ImGuiWindow *host = ImGui::GetCurrentWindow();
    const bool fits = (host->RootWindow->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
    if (gs.fill_w) {
      const ImGuiStyle &st = ImGui::GetStyle();
      float natural = 0.0f; // the columns at their least widths, with their padding and borders
      for (std::size_t i = 0; i < ft->least.size(); ++i)
        natural += (ft->least[i] > 0.0f ? ui_px(ft->least[i]) : ft->drawn[i]) +
                   2.0f * st.CellPadding.x + 1.0f;
      outer.x = fits || availW < natural ? natural : 0.0f; // 0: the room there is
    }
    if (!fits) {
      gs.fill_room = true;
      gs.room = ImGui::GetContentRegionAvail().y - ft->below;
      if (gs.room > 0.0f)
        outer.y = gs.room; // a table with no ScrollY is at least that tall
    }
  }
  const bool open = ImGui::BeginTable(tid.c_str(), gs.cols, flags, outer);
  if (open) {
    gs.resizable = layout.resizable;
    gs.header = layout.header_row;
    bool stretch_before = false; // a stretch column left of this one (GridState::after_stretch)
    for (int i = 0; i < gs.cols; ++i) {
      ImGuiTableColumnFlags cf = ImGuiTableColumnFlags_WidthStretch;
      float w = 1.0f;
      if (i < static_cast<int>(layout.col_widths.size())) {
        const ariadne::Track &t = layout.col_widths[i];
        if (t.unit == ariadne::Unit::Px && gs.fill_w) { // filling: from its least width, by it
          cf = ImGuiTableColumnFlags_WidthStretch;
          w = ui_px(ft->least[static_cast<std::size_t>(i)]);
        } else if (t.unit == ariadne::Unit::Px) {
          cf = ImGuiTableColumnFlags_WidthFixed;
          w = ui_px(t.value);
        } else if (t.unit == ariadne::Unit::Percent) {
          cf = ImGuiTableColumnFlags_WidthStretch;
          w = t.value;
        } else {
          cf = ImGuiTableColumnFlags_WidthFixed;
          w = 0.0f; // Auto → fit content
        }
      }
      // §11.4: a persisted width (seed_grid_columns, px) is the column's create-time init value,
      // which ImGui applies only when it creates the table, so a live drag wins. A fixed column
      // takes it as its width; a stretch column as its weight, so the stretch columns keep their
      // persisted proportions at any table width.
      if (layout.resizable && haveColumnSeed && !gs.fill_w && // a filling table's are in `least`
          i < static_cast<int>(m_pendingColumns.size()) &&
          m_pendingColumns[static_cast<std::size_t>(i)] > 0.0f)
        w = ui_px(m_pendingColumns[static_cast<std::size_t>(i)]);
      ImGui::TableSetupColumn("", cf, w);
      gs.after_stretch.push_back(stretch_before);
      stretch_before = stretch_before || cf == ImGuiTableColumnFlags_WidthStretch;
    }
    gs.fits = (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
    m_grids.push_back(std::move(gs));
  } else if (gs.color_pushes) {
    ImGui::PopStyleColor(gs.color_pushes); // no EndTable when BeginTable() is false
  }
  return open;
#else
  (void)layout;
  (void)id;
  m_haveTracks = m_haveColumns =
      false;   // consume the seed even in the inert build (parity with begin_window's #else)
  return true; // stub: emit the children as a plain vertical flow
#endif
}

#ifdef CVC_ENABLE_IMGUI
// The width a flowing row keeps for the cell just ended (the last item, its group), for next
// frame's wrap; `kept` is what it kept last frame. One that ran past the line's end has the width
// it took. One that reached the end filled it: a widget as wide as the line's room (a field, a
// list) stretches to whatever is left, so beside other cells it keeps 0 and never moves down a
// line for its width (a scroll bar coming in would send a side panel below the views). At the
// start of a line it keeps what it had: it went there because it ran past the end beside the
// others, and on a line of its own it fills that line, a width that says nothing of whether it
// would fit back beside them (it would come back, run past, and go down again, frame after frame).
static float flow_cell_width(float flow_left, float flow_right, float kept) {
  const float left = ImGui::GetItemRectMin().x;
  const float right = ImGui::GetItemRectMax().x;
  if (right >= flow_right - 1.0f && right <= flow_right + 1.0f)
    return left <= flow_left + 1.0f ? kept : 0.0f;
  return ImGui::GetItemRectSize().x;
}
#endif

#ifdef CVC_ENABLE_IMGUI
// In a window that fits its content, a cell after a stretch column leaves the window's ideal width
// as it found it. Its left edge moves with the window's width: a widget in it that asks the window
// for more than the cell has (a tab bar, for all its tabs at their full widths) would get it, move
// right with the wider column before it, and ask again, frame after frame, until the window was as
// wide as the view. The table reports the width it needs itself (its columns' widths when they fit
// their content), and the cell's widgets fit what the column gives them.
static void keep_ideal_width(bool fits, const std::vector<bool> &after_stretch, int cols, int cell,
                             float ideal_x) {
  if (!fits || cell <= 0)
    return;
  const int col = (cell - 1) % cols; // the cell just drawn
  if (col < static_cast<int>(after_stretch.size()) && after_stretch[static_cast<std::size_t>(col)])
    ImGui::GetCurrentWindow()->DC.IdealMaxPos.x = ideal_x;
}
#endif

void ImGuiBackend::grid_next_cell() {
#ifdef CVC_ENABLE_IMGUI
  if (m_grids.empty())
    return;
  GridState &g = m_grids.back();
  if (g.flow) {
    if (g.cell > 0) {
      ImGui::EndGroup();
      ImGuiStorage *store = ImGui::GetStateStorage();
      const auto key = [&](int i) { return ImHashData(&i, sizeof i, g.flow_key); };
      store->SetFloat(key(g.cell - 1), flow_cell_width(g.flow_left, g.flow_right,
                                                       store->GetFloat(key(g.cell - 1), 0.0f)));
      // The next cell on this line (after the one just ended), unless last frame's width of it
      // would run past the room: then it starts the next line. One that filled the line (0) stays.
      const float next = store->GetFloat(key(g.cell), 0.0f);
      const float x1 = ImGui::GetItemRectMax().x;
      if (!(next > 0.0f && x1 + ImGui::GetStyle().ItemSpacing.x + next > g.flow_right))
        ImGui::SameLine();
    }
    ImGui::BeginGroup();
    ++g.cell;
    return;
  }
  if (g.split) {
    const int i = g.cell;
    const int n = static_cast<int>(g.pane_keys.size());
    if (i > 0)
      ImGui::EndChild(); // close the previous pane -> back to the parent window
    // Now in the parent window, whose StateStorage holds the pane-height slots seeded in
    // begin_grid. Re-resolve pointers by key HERE (never cached across begin_grid's insert loop):
    // every slot already exists, so these GetFloatRef calls cannot insert/realloc, and the two the
    // splitter needs stay valid together.
    ImGuiStorage *store = ImGui::GetStateStorage();
    if (i > 0 && i - 1 < n && i < n) {
      float *a = store->GetFloatRef(g.pane_keys[i - 1]);
      float *b = store->GetFloatRef(g.pane_keys[i]);
      row_splitter(4.0f, a, b, 24.0f, 24.0f, g.split_long_axis);
    }
    const float h = (i < n) ? store->GetFloat(g.pane_keys[i]) : 0.0f;
    const std::string pid = "##cvcg.pane" + std::to_string(i);
    // A pane is as wide as its window, unless the window fits its widgets: then the window takes
    // its width from the panes', which fit their own widgets.
    const bool fit = (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
    ImGui::BeginChild(pid.c_str(), ImVec2(0.0f, h),
                      ImGuiChildFlags_Borders | (fit ? ImGuiChildFlags_AutoResizeX : 0));
    ++g.cell;
    return;
  }
  // Table mode: at each new row, honour the row's min-height.
  keep_ideal_width(g.fits, g.after_stretch, g.cols, g.cell, g.ideal_x);
  const int col = g.cell % g.cols;
  const int row = g.cell / g.cols;
  if (col == 0) {
    const float h = (row < static_cast<int>(g.row_px.size())) ? g.row_px[row] : 0.0f;
    ImGui::TableNextRow(row == 0 && g.header ? ImGuiTableRowFlags_Headers : ImGuiTableRowFlags_None,
                        h);
    if (g.fill && row < 3) // where the header and the first rows start, for their heights
      if (const ImGuiTable *t = ImGui::GetCurrentTable())
        g.row_y.push_back(t->RowPosY1);
  }
  g.ideal_x = ImGui::GetCurrentWindow()->DC.IdealMaxPos.x;
  ImGui::TableSetColumnIndex(col);
  ++g.cell;
#endif
}

void ImGuiBackend::end_grid() {
#ifdef CVC_ENABLE_IMGUI
  if (m_grids.empty())
    return;
  const GridState g = m_grids.back();
  m_grids.pop_back();
  // §11.4: snapshot the (possibly dragged) pane sizes for the core to persist; clear it for a
  // non-split grid so a stale split's sizes are never reported against it.
  m_lastGridTracks.clear();
  m_lastGridColumns.clear();
  m_lastFitRows = -1;
  if (g.flow) {
    if (g.cell > 0) {
      ImGui::EndGroup();
      int last = g.cell - 1; // its width, for next frame's wrap (grid_next_cell)
      ImGuiStorage *store = ImGui::GetStateStorage();
      const ImGuiID k = ImHashData(&last, sizeof last, g.flow_key);
      store->SetFloat(k, flow_cell_width(g.flow_left, g.flow_right, store->GetFloat(k, 0.0f)));
    }
  } else if (g.split) {
    if (g.cell > 0)
      ImGui::EndChild(); // close the last pane FIRST -> back to the parent window, whose
                         // StateStorage holds the pane slots we snapshot by key next.
    ImGuiStorage *store = ImGui::GetStateStorage();
    for (unsigned int k : g.pane_keys)
      m_lastGridTracks.push_back(store->GetFloat(k) / ui_px(1.0f)); // logical px, as seeded
  } else {
    // §11.4: a resizable table's column widths (the width each column was given this frame, the
    // value TableSetupColumn takes back), read before EndTable while the table is current. Not
    // before its layout is locked (its first row), when the widths are not computed yet.
    const ImGuiTable *t = ImGui::GetCurrentTable();
    FillTable *ft = nullptr;
    if (g.fill) {
      ft = &m_fillTables[g.fill_key];
      if (t && t->IsLayoutLocked && static_cast<int>(ft->least.size()) == t->ColumnsCount) {
        // A drag of a seam (this frame or the last) moves the px columns' least widths with it:
        // the proportions drawn, totalling what they did, so a window that fits the table stays
        // as wide, and the user's columns are what persists.
        if (g.fill_w && (t->ResizedColumn != -1 || t->LastResizedColumn != -1)) {
          float least = 0.0f, drawn = 0.0f;
          for (int i = 0; i < t->ColumnsCount; ++i)
            if (ft->least[static_cast<std::size_t>(i)] > 0.0f) {
              least += ft->least[static_cast<std::size_t>(i)];
              drawn += t->Columns[i].WidthGiven;
            }
          if (drawn > 0.0f)
            for (int i = 0; i < t->ColumnsCount; ++i)
              if (ft->least[static_cast<std::size_t>(i)] > 0.0f)
                ft->least[static_cast<std::size_t>(i)] = t->Columns[i].WidthGiven * least / drawn;
        }
        for (int i = 0; i < t->ColumnsCount; ++i)
          ft->drawn[static_cast<std::size_t>(i)] = t->Columns[i].WidthGiven;
      }
      // The header's height and a row's: from where the rows started (the one row's own end when
      // there is only one).
      if (g.row_y.size() >= 2)
        ft->head_h = g.row_y[1] - g.row_y[0];
      if (g.row_y.size() >= 3)
        ft->row_h = g.row_y[2] - g.row_y[1];
      else if (g.row_y.size() == 2 && t)
        ft->row_h = t->RowPosY2 - g.row_y[1];
      if (!g.fill_room)
        m_lastFitRows = 0;
      else if (ft->head_h > 0.0f && ft->row_h > 0.0f) // else not measured yet: next frame
        m_lastFitRows = ImMax(0, static_cast<int>((g.room - ft->head_h - 2.0f) / ft->row_h));
    }
    if (g.resizable && t && t->IsLayoutLocked)
      for (int i = 0; i < t->ColumnsCount; ++i)
        m_lastGridColumns.push_back(
            g.fill_w && ft->least[static_cast<std::size_t>(i)] > 0.0f
                ? ft->least[static_cast<std::size_t>(i)] // logical px already
                : t->Columns[i].WidthGiven / ui_px(1.0f));
    keep_ideal_width(g.fits, g.after_stretch, g.cols, g.cell, g.ideal_x);
    ImGui::EndTable();
    if (ft) { // what the window draws after it, measured at end_window
      ft->end_y = ImGui::GetCursorPosY();
      m_lastFillTable = g.fill_key;
      m_lastFillWindow = ImGui::GetCurrentWindow();
    }
    if (g.color_pushes)
      ImGui::PopStyleColor(g.color_pushes);
  }
#endif
}

void ImGuiBackend::seed_grid_tracks(const std::vector<float> &sizes) {
  m_pendingTracks = sizes;
  m_haveTracks = true;
}

std::vector<float> ImGuiBackend::grid_tracks() const { return m_lastGridTracks; }

void ImGuiBackend::seed_grid_columns(const std::vector<float> &widths) {
  m_pendingColumns = widths;
  m_haveColumns = true;
}

std::vector<float> ImGuiBackend::grid_columns() const { return m_lastGridColumns; }
int ImGuiBackend::grid_fit_rows() const { return m_lastFitRows; }
void ImGuiBackend::begin_disabled() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::BeginDisabled(true); // §4 enabled_when/disabled_when: grey + non-interactive
#endif
}
void ImGuiBackend::end_disabled() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::EndDisabled();
#endif
}

ImFont *ImGuiBackend::family_face(const std::string &family, unsigned style) const {
#ifdef CVC_ENABLE_IMGUI
  ImGuiIO &io = ImGui::GetIO();
  if (family == "ui" || family.empty()) {
    if (style == 0)
      return io.FontDefault ? io.FontDefault
                            : (io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr);
    return ImGuiOverlay::uiFontFace(io, style);
  }
  if (family == "mono")
    return ImGuiOverlay::monoFont(io, style);
  if (m_missingFamilies.count(family) != 0)
    return nullptr;
  ImFont *f = ImGuiOverlay::familyFont(io, family, style);
  if (f == nullptr && style == 0 && !io.Fonts->Locked) {
    m_missingFamilies.insert(family);
    std::fprintf(stderr,
                 "ari: font: no font directory has the family '%s' (fonts/README.md) — drawn in "
                 "the surrounding font\n",
                 family.c_str());
  }
  return f;
#else
  (void)family;
  (void)style;
  return nullptr;
#endif
}

// The font's faces where it is its family's regular face (the UI font, or a `font:` scope's
// family); a face a widget pushed for its weight or style has none here.
void ImGuiBackend::text_faces(ImFont *own[4], ImFont *mono[4]) const {
  for (unsigned st = 0; st < 4; ++st)
    own[st] = mono[st] = nullptr;
#ifdef CVC_ENABLE_IMGUI
  ImGuiIO &io = ImGui::GetIO();
  own[0] = ImGui::GetFont();
  const std::string family = m_fontScopes.empty() ? "ui" : m_fontScopes.back().family;
  if (family_face(family, 0) == own[0])
    for (unsigned st = 1; st < 4; ++st)
      own[st] = family_face(family, st);
  for (unsigned st = 0; st < 4; ++st)
    mono[st] = ImGuiOverlay::monoFont(io, st);
#endif
}

// ARIADNE_SPEC.md 10.2: the scope's family and style are the widget's where it sets them, else the
// surrounding scope's. Its face is the family's own for that style, else the nearest it has (bold
// for bold italic, then upright), else its regular face: a widget is not synthesized, as a rich
// text's runs are. A family with no face at all keeps the surrounding font, at the new size.
ImFont *ImGuiBackend::scope_face(const cvc::ariadne::WidgetFont &f, FontScope &s,
                                 float &size) const {
  size = 0.0f;
#ifdef CVC_ENABLE_IMGUI
  constexpr unsigned kBold = ariadne::text_style::bold, kItalic = ariadne::text_style::italic;
  if (!f.family.empty() && family_face(f.family, 0)) // else the surrounding family, with its faces
    s.family = f.family;
  if (f.weight != 0)
    s.style = (s.style & ~kBold) | (f.weight >= 600 ? kBold : 0u);
  if (f.italic >= 0)
    s.style = (s.style & ~kItalic) | (f.italic ? kItalic : 0u);
  ImFont *font = family_face(s.family, s.style);
  if (!font && s.style == (kBold | kItalic))
    font = family_face(s.family, kBold);
  if (!font && s.style != 0)
    font = family_face(s.family, s.style & kItalic);
  if (!font && s.style != 0)
    font = family_face(s.family, 0);
  if (f.size.unit == ariadne::Unit::Px)
    size = f.size.value;
  else if (f.size.unit == ariadne::Unit::Percent)
    size = ImGui::GetCurrentContext()->FontSizeBase * f.size.value / 100.0f;
  return font;
#else
  (void)f;
  (void)s;
  return nullptr;
#endif
}

void ImGuiBackend::begin_font(const cvc::ariadne::WidgetFont &f) {
#ifdef CVC_ENABLE_IMGUI
  FontScope s = m_fontScopes.empty() ? FontScope{} : m_fontScopes.back();
  s.pushed = false;
  float size = 0.0f; // 0: the surrounding size
  ImFont *font = scope_face(f, s, size);
  if (font || size > 0.0f) {
    ImGui::PushFont(font, size);
    s.pushed = true;
  }
  m_fontScopes.push_back(std::move(s));
#else
  (void)f;
#endif
}

void ImGuiBackend::end_font() {
#ifdef CVC_ENABLE_IMGUI
  if (m_fontScopes.empty())
    return;
  if (m_fontScopes.back().pushed)
    ImGui::PopFont();
  m_fontScopes.pop_back();
#endif
}
void ImGuiBackend::set_tooltip(const char *text) {
#ifdef CVC_ENABLE_IMGUI
  // AllowWhenDisabled: the core emits the tooltip while still inside a begin_disabled() scope
  // (enabled_when/disabled_when), and a bare IsItemHovered() returns false for disabled items —
  // yet a disabled control is exactly where "why is this greyed out?" tooltip matters most.
  // fit_tip::show wraps the text to fit the viewport and keeps the tooltip inside it.
  if (text && *text && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    fit_tip::show(text);
#else
  (void)text;
#endif
}
// CV8c: the core's own tf_editor (tf_editor_draw.cpp), on canvas() and these.
struct ImGuiBackend::Trailers {
#ifdef CVC_ENABLE_IMGUI
  std::vector<ImGuiLastItemData> items;
#endif
};

bool ImGuiBackend::begin_tooltip(bool always) {
#ifdef CVC_ENABLE_IMGUI
  // As set_tooltip, over a disabled item too; `always`, while a drag goes on off the item.
  if (!always && !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    return false;
  return fit_tip::begin(); // its text wraps to fit the viewport, and it stays inside it
#else
  (void)always;
  return false;
#endif
}
void ImGuiBackend::end_tooltip() {
#ifdef CVC_ENABLE_IMGUI
  fit_tip::end();
#endif
}
void ImGuiBackend::swatch(const float rgb[3]) {
#ifdef CVC_ENABLE_IMGUI
  const float sz = ImGui::GetTextLineHeight();
  ImGui::ColorButton("##swatch", ImVec4(rgb[0], rgb[1], rgb[2], 1.0f),
                     ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoDragDrop,
                     ImVec2(sz, sz));
  ImGui::SameLine();
#else
  (void)rgb;
#endif
}
void ImGuiBackend::begin_trailer() {
#ifdef CVC_ENABLE_IMGUI
  if (!m_trailers)
    m_trailers = std::make_shared<Trailers>();
  m_trailers->items.push_back(ImGui::GetCurrentContext()->LastItemData);
#endif
}
void ImGuiBackend::end_trailer() {
#ifdef CVC_ENABLE_IMGUI
  if (!m_trailers || m_trailers->items.empty())
    return;
  ImGui::GetCurrentContext()->LastItemData = m_trailers->items.back();
  m_trailers->items.pop_back();
#endif
}
bool ImGuiBackend::begin_popup(const char *id, bool open) {
#ifdef CVC_ENABLE_IMGUI
  if (open)
    ImGui::OpenPopup(id);
  return ImGui::BeginPopup(id);
#else
  (void)id;
  (void)open;
  return false;
#endif
}
void ImGuiBackend::end_popup() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::EndPopup();
#endif
}
void ImGuiBackend::close_popup() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::CloseCurrentPopup();
#endif
}
void ImGuiBackend::same_line() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::SameLine();
#endif
}
ariadne::ColorEdit ImGuiBackend::color_picker(const char *label, const float rgb[3],
                                              const float ref[3]) {
  ariadne::ColorEdit e;
#ifdef CVC_ENABLE_IMGUI
  float c[4] = {rgb[0], rgb[1], rgb[2], 1.0f};
  const float r[4] = {ref[0], ref[1], ref[2], 1.0f};
  e.drawn = true;
  e.changed = e.committed = ImGui::ColorPicker4(label, c, ImGuiColorEditFlags_NoAlpha, r);
  for (int k = 0; k < 3; ++k)
    e.rgb[k] = e.changed ? c[k] : rgb[k];
#else
  (void)label;
  (void)ref;
  for (int k = 0; k < 3; ++k)
    e.rgb[k] = rgb[k];
#endif
  return e;
}
double ImGuiBackend::ui_seconds() const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext())
    return ImGui::GetTime();
#endif
  return ariadne::Backend::ui_seconds();
}
float ImGuiBackend::hover_delay(bool brief) const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext())
    return brief ? ImGui::GetStyle().HoverDelayShort : ImGui::GetStyle().HoverDelayNormal;
#endif
  return ariadne::Backend::hover_delay(brief);
}

// §10.2 a tooltip with a document's options. Sizes and padding are document px at the UI's size
// (ui_px), a percent one of the viewport's; the colours replace the style's PopupBg, Text and
// Border for it alone. Its font is a `font:` scope's face and size (scope_face) inside the
// widget's own scope: each part it leaves out the widget's font's, a percent of that font's size.
// The picture is the published image's texture, never drawn larger than its own pixels at its
// scale.
void ImGuiBackend::set_tooltip_styled(const char *text, const ariadne::TooltipOptions &o) {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    show_styled_tooltip(text, o);
#else
  (void)text;
  (void)o;
#endif
}

// §8.4 the main window's canvas's. The core gives one while the last pointer event it was posted
// was over the canvas and over no window, which can be stale: the pointer has left the OS window
// (or a finger lifted), or a menu, a window or a modal opened under a resting pointer, or the
// host marked the move with the frame before's WantCaptureMouse. So it shows only while ImGui,
// this frame, has a pointer and does not want it.
void ImGuiBackend::set_main_window_tooltip(const char *text, const ariadne::TooltipOptions *o) {
#ifdef CVC_ENABLE_IMGUI
  if (!ImGui::IsMousePosValid() || ImGui::GetIO().WantCaptureMouse)
    return;
  if (o)
    show_styled_tooltip(text, *o);
  else if (text && *text)
    fit_tip::show(text);
#else
  (void)text;
  (void)o;
#endif
}

void ImGuiBackend::show_styled_tooltip(const char *text, const ariadne::TooltipOptions &o) {
#ifdef CVC_ENABLE_IMGUI
  const ImVec2 screen = ImGui::GetMainViewport()->Size;
  const auto extent = [](const ariadne::TooltipExtent &e, float across) {
    if (!e.set())
      return 0.0f;
    return e.percent ? e.px(across) : ui_px(e.value);
  };
  const auto colour = [](const ariadne::ItemColor &c) {
    return ImVec4(c.rgb[0], c.rgb[1], c.rgb[2], 1.0f);
  };
  fit_tip::Style st;
  st.width = extent(o.width, screen.x);
  st.height = extent(o.height, screen.y);
  st.max_width = extent(o.max_width, screen.x);
  st.max_height = extent(o.max_height, screen.y);
  if (o.font.any()) {
    FontScope s = m_fontScopes.empty() ? FontScope{} : m_fontScopes.back();
    st.font = scope_face(o.font, s, st.font_size);
  }
  st.has_text = o.color.set;
  st.text = colour(o.color);
  st.has_fill = o.background.set;
  st.fill = colour(o.background);
  st.has_border = o.border.set;
  st.border = colour(o.border);
  st.no_border = o.no_border;
  if (o.pad_x >= 0.0f || o.pad_y >= 0.0f) {
    const ImVec2 theme = ImGui::GetStyle().WindowPadding;
    st.has_padding = true;
    st.padding = ImVec2(o.pad_x >= 0.0f ? ui_px(o.pad_x) : theme.x,
                        o.pad_y >= 0.0f ? ui_px(o.pad_y) : theme.y);
  }
  if (const auto it = o.image.empty() ? m_images.end() : m_images.find(o.image);
      it != m_images.end() && it->second.img.width() > 0 && it->second.img.height() > 0) {
    // Its room from the picture's own size; its texture once GL is loaded (a context with none,
    // as a test's, keeps the room and draws nothing in it).
    const float k = ui_px(1.0f) / static_cast<float>(o.image_scale > 0.0 ? o.image_scale : 1.0);
    st.image_size = ImVec2(static_cast<float>(it->second.img.width()) * k,
                           static_cast<float>(it->second.img.height()) * k);
    int W = 0, H = 0;
#ifdef __EMSCRIPTEN__
    const bool gl_loaded = true; // WebGL's entry points are functions, in every context
#else
    const bool gl_loaded = glad_glGenTextures != nullptr; // glad fills them in with a context
#endif
    if (gl_loaded)
      st.image = static_cast<ImTextureID>(
          static_cast<std::intptr_t>(image_texture(o.image.c_str(), W, H)));
  }
  fit_tip::show_styled(text, st);
#else
  (void)text;
  (void)o;
#endif
}

bool ImGuiBackend::item_shows_tooltip() {
#ifdef CVC_ENABLE_IMGUI
  return ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled); // as set_tooltip's
#else
  return false;
#endif
}

void ImGuiBackend::item_badge(const char *text) {
#ifdef CVC_ENABLE_IMGUI
  // Over the item just drawn (a picture), on the window's draw list, so the picture stays the item:
  // the picture dimmed, the text centred on it, a third of its height (within one and four lines
  // of text, and narrower than the picture).
  const ImVec2 a = ImGui::GetItemRectMin(), z = ImGui::GetItemRectMax();
  const float w = z.x - a.x, h = z.y - a.y;
  if (!text || !*text || !(w > 0.0f) || !(h > 0.0f))
    return;
  ImDrawList *dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(a, z, IM_COL32(0, 0, 0, 140));
  ImFont *font = ImGui::GetFont();
  const float line = ImGui::GetFontSize();
  float size = std::clamp(h / 3.0f, line, 4.0f * line);
  ImVec2 ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
  if (ts.x > 0.9f * w) {
    size = std::max(0.5f * line, size * 0.9f * w / ts.x);
    ts = font->CalcTextSizeA(size, FLT_MAX, 0.0f, text);
  }
  dl->AddText(font, size, ImVec2(a.x + (w - ts.x) * 0.5f, a.y + (h - ts.y) * 0.5f),
              IM_COL32(255, 255, 255, 255), text);
#else
  (void)text;
#endif
}

void ImGuiBackend::push_id(const char *id) { ui::PushId(id); }
void ImGuiBackend::pop_id() { ui::PopId(); }

float ImGuiBackend::line_room() const {
#ifdef CVC_ENABLE_IMGUI
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  float room = ImGui::GetContentRegionAvail().x;
  const bool fitting =
      (win->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0 || win->AutoFitFramesX > 0;
  if (fitting && !ImGui::GetCurrentTable()) {
    // Such a window is as wide as its widest line, so its own width says nothing.
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    const ImGuiStyle &style = ImGui::GetStyle();
    const float x = ImGui::GetCursorScreenPos().x;
    if (win->Flags & ImGuiWindowFlags_ChildWindow) {
      // A child (a panel's region that fits its widgets) stays where its parent put it: its
      // room runs to its parent's right edge, or the view's where the parent fits too.
      const ImGuiWindow *parent = win->ParentWindow;
      const bool parent_fits = parent == nullptr ||
                               (parent->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0 ||
                               parent->AutoFitFramesX > 0;
      const float right = parent_fits ? vp->WorkPos.x + vp->WorkSize.x - style.ScrollbarSize
                                      : parent->WorkRect.Max.x;
      room = right - x - style.WindowPadding.x;
    } else {
      // A window's room is the widest it can be, the view less ImGui's safe-area padding each
      // side, wherever it opened: one opened near the view's right edge is moved in, not wrapped
      // there (cvcgl_imgui_view_shrink).
      room = vp->WorkSize.x - 2.0f * style.DisplaySafeAreaPadding.x - (x - win->Pos.x) -
             style.WindowPadding.x - style.ScrollbarSize;
    }
  }
  // §3.0.2 inside a group with max_width:, no further than its column's right edge.
  if (!m_maxWidths.empty())
    room = std::min(room, m_maxWidths.back().right - ImGui::GetCursorScreenPos().x);
  return room;
#else
  return 0.0f;
#endif
}

// §3.0.2 the column a group with max_width: draws its children in: the line's room, at most `px`
// (the document's), centred by an indent. GetContentRegionAvail reads the window's content region
// and wrapping its work rect, so both end at the column's right edge until end_max_width puts them
// back.
void ImGuiBackend::begin_max_width(float px) {
#ifdef CVC_ENABLE_IMGUI
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  MaxWidthFrame f;
  f.work_max_x = win->WorkRect.Max.x;
  f.content_max_x = win->ContentRegionRect.Max.x;
  const float cap = ui_px(px);
  const float room = line_room();
  // Centred in a window with a width of its own (a maximized one). A window that fits its content
  // is as wide as the column makes it: there the room is the widest it could be, and an indent
  // would only widen it.
  const bool fitting =
      ((win->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0 || win->AutoFitFramesX > 0) &&
      !ImGui::GetCurrentTable();
  f.indent = !fitting && room > cap ? std::floor((room - cap) * 0.5f) : 0.0f;
  if (f.indent > 0.0f)
    ImGui::Indent(f.indent);
  f.right = ImGui::GetCursorScreenPos().x + std::max(1.0f, std::min(room, cap));
  win->WorkRect.Max.x = std::min(win->WorkRect.Max.x, f.right);
  win->ContentRegionRect.Max.x = std::min(win->ContentRegionRect.Max.x, f.right);
  m_maxWidths.push_back(f);
#else
  (void)px;
#endif
}

void ImGuiBackend::end_max_width() {
#ifdef CVC_ENABLE_IMGUI
  if (m_maxWidths.empty())
    return;
  const MaxWidthFrame f = m_maxWidths.back();
  m_maxWidths.pop_back();
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  win->WorkRect.Max.x = f.work_max_x;
  win->ContentRegionRect.Max.x = f.content_max_x;
  if (f.indent > 0.0f)
    ImGui::Unindent(f.indent);
#endif
}

float ImGuiBackend::room_below() {
#ifdef CVC_ENABLE_IMGUI
  const ImGuiWindow *win = ImGui::GetCurrentWindow();
  if ((win->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0)
    return -1.0f;
  float below = win->ContentRegionRect.Max.y - win->DC.CursorPos.y;
  ImGuiContext &g = *ImGui::GetCurrentContext(); // its tables' pool has no const lookup
  for (int i = 0; i < g.TablesTempDataStacked && i < g.TablesTempData.Size; ++i)
    if (const ImGuiTable *t = g.Tables.GetByIndex(g.TablesTempData[i].TableIndex))
      if (t->InnerWindow == win)
        below -= t->RowCellPaddingY;
  return std::max(below, 0.0f);
#else
  return -1.0f;
#endif
}

// §3.0.2 a group's scroll: its children in a child window as wide as the line and as tall as the
// room left below it, which scrolls them on its own, so the window around it does not scroll. In
// a window that fits its content they are drawn inline: the window fits them.
void ImGuiBackend::begin_scroll(const char *id) {
#ifdef CVC_ENABLE_IMGUI
  const float room = room_below();
  const bool child = room >= 0.0f;
  if (child) {
    std::string cid = "##scroll.";
    cid += id ? id : "";
    ImGui::BeginChild(cid.c_str(), ImVec2(0.0f, std::max(room, 2.0f * ImGui::GetFrameHeight())),
                      ImGuiChildFlags_None);
  }
  m_scrolls.push_back(child);
#else
  (void)id;
#endif
}

void ImGuiBackend::end_scroll() {
#ifdef CVC_ENABLE_IMGUI
  if (m_scrolls.empty())
    return;
  const bool child = m_scrolls.back();
  m_scrolls.pop_back();
  if (child)
    ImGui::EndChild(); // whatever BeginChild returned
#endif
}

void ImGuiBackend::fitted_text(const char *text, const float *rgb) {
#ifdef CVC_ENABLE_IMGUI
  if (rgb)
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(rgb[0], rgb[1], rgb[2], 1.0f));
  // §5.28 a drag over it selects a part of it, in place.
  TextSelection &ts = context_menus().sel;
  TextSelection::Item it = ts.begin_item();
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  ImVec2 at;
  float wrap = 0.0f;
  const auto draw = [&] { // where TextUnformatted puts it, and the width it wraps at
    at = ImVec2(win->DC.CursorPos.x, win->DC.CursorPos.y + win->DC.CurrLineTextBaseOffset);
    wrap = ImGui::CalcWrapWidthForPos(win->DC.CursorPos, win->DC.TextWrapPos);
    ImGui::TextUnformatted(text);
  };
  // A line that fits draws as it always did; a wider one wraps at a word where the line ends
  // (a phone's narrow window), as a rich text paragraph does. A single word draws as it always
  // did too: ImGui would break it between its letters ("pts" in a narrow table column, as
  // "pt" over "s").
  const float room = line_room();
  if (room > ImGui::GetFontSize() && std::strchr(text, ' ') != nullptr &&
      ImGui::CalcTextSize(text).x > room) {
    ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + room);
    draw();
    ImGui::PopTextWrapPos();
  } else {
    draw();
  }
  const std::size_t n = std::strlen(text);
  ts.end_item(it, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), text, n,
              [&](TextSelection::Layout &L) { L.add_text(0, n, at, wrap, ImGui::GetFontSize()); });
  if (rgb)
    ImGui::PopStyleColor();
#else
  if (rgb)
    ui::TextLineColored(text, rgb[0], rgb[1], rgb[2]);
  else
    ui::TextLine(text);
#endif
}

// §5.28 each text has a context menu: Copy (a value's: the value), and Select text...
void ImGuiBackend::text_line(const char *text) {
  fitted_text(text, nullptr);
  copy_menu(text ? text : "");
}
void ImGuiBackend::text_value(const char *label, const std::string &value) {
  // A non-empty label prefixes "label: value"; an empty label shows just the value (e.g. a roster
  // name bound with no caption).
  std::string line = (label && *label) ? (std::string(label) + ": " + value) : value;
  fitted_text(line.c_str(), nullptr);
  copy_menu(value);
}
void ImGuiBackend::text_line_colored(const char *text, const float rgb[3]) {
  fitted_text(text, rgb);
  copy_menu(text ? text : "");
}
void ImGuiBackend::text_value_colored(const char *label, const std::string &value,
                                      const float rgb[3]) {
  std::string line = (label && *label) ? (std::string(label) + ": " + value) : value;
  fitted_text(line.c_str(), rgb);
  copy_menu(value);
}
void ImGuiBackend::begin_text_color(const float rgb[3]) {
#ifdef CVC_ENABLE_IMGUI
  ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(rgb[0], rgb[1], rgb[2], 1.0f));
  ++m_textColorPushes;
#else
  (void)rgb;
#endif
}
void ImGuiBackend::end_text_color() {
#ifdef CVC_ENABLE_IMGUI
  if (m_textColorPushes > 0) {
    ImGui::PopStyleColor();
    --m_textColorPushes;
  }
#endif
}
bool ImGuiBackend::text_runs(const std::vector<cvc::ariadne::TextRun> &runs, const float *rgb) {
#ifdef CVC_ENABLE_IMGUI
  // Each run right after the last (SameLine with no spacing), a picture as tall as a line of text
  // at its own shape; a picture not published yet shows its text.
  const float lh = ImGui::GetTextLineHeight();
  if (rgb)
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(rgb[0], rgb[1], rgb[2], 1.0f));
  // §5.28 a drag over it selects a part of it, in place: where each run was drawn, and a picture's
  // width (< 0: a text), kept while its layout may be asked for.
  TextSelection &ts = context_menus().sel;
  TextSelection::Item it = ts.begin_item();
  std::vector<std::pair<ImVec2, float>> placed;
  ImGui::BeginGroup();
  bool first = true;
  for (const cvc::ariadne::TextRun &r : runs) {
    if (!first)
      ImGui::SameLine(0.0f, 0.0f);
    first = false;
    int W = 0, H = 0;
    const unsigned int tex = r.image.empty() ? 0 : image_texture(r.image.c_str(), W, H);
    if (tex != 0 && W > 0 && H > 0) {
      ImGui::Image(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)),
                   ImVec2(lh * static_cast<float>(W) / static_cast<float>(H), lh));
      if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
        fit_tip::show(r.text.c_str()); // its :shortcode:
      if (it.want)
        placed.emplace_back(ImGui::GetItemRectMin(), ImGui::GetItemRectSize().x);
    } else {
      ImGui::TextUnformatted(r.text.data(), r.text.data() + r.text.size());
      if (it.want)
        placed.emplace_back(ImGui::GetItemRectMin(), -1.0f);
    }
  }
  ImGui::EndGroup();
  std::string shown; // a picture as its :shortcode:
  for (const cvc::ariadne::TextRun &r : runs)
    shown += r.text;
  ts.end_item(it, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), shown.data(),
              shown.size(), [&](TextSelection::Layout &L) {
                std::size_t b = 0;
                for (std::size_t i = 0; i < runs.size() && i < placed.size(); ++i) {
                  const std::size_t e = b + runs[i].text.size();
                  if (placed[i].second >= 0.0f)
                    L.add_picture(b, e, placed[i].first, placed[i].second, lh);
                  else
                    L.add_text(b, e, placed[i].first, 0.0f, ImGui::GetFontSize());
                  b = e;
                }
              });
  if (rgb)
    ImGui::PopStyleColor();
  copy_menu(shown);
  return true;
#else
  (void)runs;
  (void)rgb;
  return false;
#endif
}
// §5.20 a rich text, laid out by layout_rich_text in px at the width its line has (in a window that
// fits its content, as wide as its longest line up to the view's edge), size: bounding it. The
// paragraph is one group, so it is the last item afterwards. Each piece of a link is an item of
// its own, submitted before the group closes, so it takes the pointer before the paragraph or a
// clickable card around it; the first piece of each is a stop for keyboard navigation. Bold,
// italic and both are the font's own faces where it has them (the UI font's, ImGuiOverlay::
// uiFontFace, or those of the family a `font:` around it names), else synthesized: bold twice, a
// pixel apart; italic slanted (its glyphs' vertices sheared). Code is in the monospace font
// (ImGuiOverlay::monoFont) where there is one, on its baseline, on a FrameBg box; a link in
// TextLink's colour, underlined. A character the face has no glyph for
// is a box (for_each_drawable), and the event names the first.
cvc::ariadne::RichTextEvent ImGuiBackend::rich_text(const std::vector<ariadne::TextRun> &runs,
                                                    const ariadne::RichTextOptions &o) {
#ifdef CVC_ENABLE_IMGUI
  ariadne::RichTextEvent ev;
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  ImFont *font = ImGui::GetFont();
  const float fs = ImGui::GetFontSize();
  const float lh = ImGui::GetTextLineHeight();
  const float bold_dx = std::max(1.0f, std::floor(fs / 14.0f));
  const float pad = std::max(1.0f, std::floor(fs * 0.15f)); // code's box, past its text
  const ImVec2 origin = ImGui::GetCursorScreenPos();
  const ImGuiStyle &style = ImGui::GetStyle();

  // The width: the line's; in a window whose width fits its content (no size:, or an auto width
  // while ImGui measures it), the room to the view's right edge, not a table cell's; size: N at
  // most.
  float width = ImGui::GetContentRegionAvail().x;
  const bool fitting =
      (win->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0 || win->AutoFitFramesX > 0;
  if (fitting && !ImGui::GetCurrentTable()) {
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    width = vp->WorkPos.x + vp->WorkSize.x - origin.x - style.WindowPadding.x - style.ScrollbarSize;
  }
  if (o.max_width > 0.0f)
    width = std::min(width, ui_px(o.max_width));
  width = std::max(width, fs); // a line holds at least a glyph or two
  // Each style's face: the font's own file for it, else the nearest, what is left synthesized.
  // Code's: the monospace font's.
  struct Face {
    ImFont *font;
    bool bold, italic; // drawn as the face's synthesized
  };
  constexpr unsigned kBold = ariadne::text_style::bold, kItalic = ariadne::text_style::italic;
  ImFont *own[4], *mono[4]; // by bold | italic
  text_faces(own, mono);
  const auto face_of = [&](unsigned style) {
    const unsigned st = style & (kBold | kItalic);
    ImFont *const *faces = (style & ariadne::text_style::code) && mono[0] ? mono : own;
    if (faces[st])
      return Face{faces[st], false, false};
    if (st == (kBold | kItalic) && faces[kBold])
      return Face{faces[kBold], false, true};
    if (st == (kBold | kItalic) && faces[kItalic])
      return Face{faces[kItalic], true, false};
    return Face{faces[0], (st & kBold) != 0, (st & kItalic) != 0};
  };
  const auto width_in = [&](ImFont *f, const char *b, const char *e) {
    return f->CalcTextSizeA(fs, FLT_MAX, 0.0f, b, e).x;
  };
  const auto measure = [&](const std::string &t, unsigned st) {
    const Face f = face_of(st);
    float w = f.bold ? bold_dx : 0.0f;
    for_each_drawable(f.font, t, [&](std::string_view s, char32_t) {
      w += width_in(f.font, s.data(), s.data() + s.size()); // a box: ImGui's fallback glyph's
    });
    return w;
  };
  const auto picture = [&](const ariadne::TextRun &r) {
    int W = 0, H = 0;
    if (image_texture(r.image.c_str(), W, H) != 0 && W > 0 && H > 0)
      return lh * static_cast<float>(W) / static_cast<float>(H);
    return measure(r.text, r.style);
  };
  const std::string ellipsis = font->IsGlyphInFont(0x2026) ? "\xE2\x80\xA6" : "...";
  const ariadne::RichLayout layout = ariadne::layout_rich_text(
      runs, o.wrap ? width : 0.0f, o.max_lines, measure, picture, ellipsis);

  // A stable id for this paragraph: its place among the paragraphs under the same id stack.
  if (m_richFrame != ImGui::GetFrameCount()) {
    m_richFrame = ImGui::GetFrameCount();
    m_richSeen.clear();
  }
  const ImGuiID key = ImGui::GetID("##ari_rich");
  const int nth = m_richSeen[key]++;
  const ImGuiID base = ImHashData(&nth, sizeof nth, key);

  // The links: each piece an item, the first one a stop for keyboard navigation. Pressed is a
  // tap: released over it, the pointer not dragged far (a finger scrolling the feed opens none).
  const int links = std::max(0, o.links);
  std::vector<int> link_state(static_cast<std::size_t>(links), 0); // 1 hovered, 2 held
  std::vector<bool> link_first(static_cast<std::size_t>(links), true);
  const float slop = ImGui::GetIO().MouseDragThreshold;
  const bool tap = !ImGui::GetIO().MouseReleased[ImGuiMouseButton_Left] ||
                   ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] <= slop * slop;
  ImGui::BeginGroup();
  int piece_no = 0;
  for (std::size_t li = 0; li < layout.lines.size(); ++li) {
    const float y = origin.y + lh * static_cast<float>(li);
    for (const ariadne::RichPiece &p : layout.lines[li].pieces) {
      ++piece_no;
      const ariadne::TextRun *run = p.run < runs.size() ? &runs[p.run] : nullptr;
      const ImRect bb(ImVec2(origin.x + p.x, y), ImVec2(origin.x + p.x + p.w, y + lh));
      if (run && run->link >= 0 && run->link < links) {
        const std::size_t k = static_cast<std::size_t>(run->link);
        const ImGuiID id = ImHashData(&piece_no, sizeof piece_no, base);
        const bool first = link_first[k];
        link_first[k] = false;
        if (!ImGui::ItemAdd(bb, id, nullptr, first ? 0 : ImGuiItemFlags_NoNav))
          continue;
        bool hovered = false, held = false;
        const bool pressed = ImGui::ButtonBehavior(bb, id, &hovered, &held);
        if (pressed && tap && ev.clicked < 0)
          ev.clicked = run->link;
        if (hovered || held) {
          link_state[k] = std::max(link_state[k], held ? 2 : 1);
          ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
          if (ev.hovered < 0)
            ev.hovered = run->link;
        }
        if (first)
          ImGui::RenderNavCursor(bb, id);
        if (k < o.link_tips.size() && !o.link_tips[k].empty() &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
          fit_tip::show(o.link_tips[k].c_str());
      } else if (p.image && run) {
        // A picture that isn't a link: its :shortcode: on hover, as in a plain line (text_runs).
        if (ImGui::ItemAdd(bb, 0) && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip))
          fit_tip::show(run->text.c_str());
      }
    }
  }

  // Draw: the code boxes first (under their text), then the text and pictures.
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const ImU32 text_col = o.rgb ? ImGui::GetColorU32(ImVec4(o.rgb[0], o.rgb[1], o.rgb[2], 1.0f))
                               : ImGui::GetColorU32(ImGuiCol_Text);
  const ImU32 link_col = ImGui::GetColorU32(ImGuiCol_TextLink);
  const ImU32 code_bg = ImGui::GetColorU32(ImGuiCol_FrameBg);
  const float ascent = ImGui::GetFontBaked() ? ImGui::GetFontBaked()->Ascent : lh * 0.8f;
  const float box_line = std::max(1.0f, std::floor(fs / 14.0f));
  for (std::size_t li = 0; li < layout.lines.size(); ++li) {
    const float y = origin.y + lh * static_cast<float>(li);
    for (const ariadne::RichPiece &p : layout.lines[li].pieces) {
      const ariadne::TextRun *run = p.run < runs.size() ? &runs[p.run] : nullptr;
      if (run && (run->style & ariadne::text_style::code) && !p.image)
        dl->AddRectFilled(ImVec2(origin.x + p.x - pad, y),
                          ImVec2(origin.x + p.x + p.w + pad, y + lh), code_bg, pad);
    }
  }
  // §5.28 a drag over it selects a part of it, in place: the highlight goes over the code boxes,
  // under the text.
  TextSelection &ts = context_menus().sel;
  TextSelection::Item sel_item = ts.begin_item();
  for (std::size_t li = 0; li < layout.lines.size(); ++li) {
    const float y = origin.y + lh * static_cast<float>(li);
    for (const ariadne::RichPiece &p : layout.lines[li].pieces) {
      const ariadne::TextRun *run = p.run < runs.size() ? &runs[p.run] : nullptr;
      const ImVec2 at(origin.x + p.x, y);
      const int link = run && run->link >= 0 && run->link < links ? run->link : -1;
      const int st = link >= 0 ? link_state[static_cast<std::size_t>(link)] : 0;
      if (p.image && run) {
        int W = 0, H = 0;
        const unsigned int tex = image_texture(run->image.c_str(), W, H);
        if (tex != 0 && W > 0 && H > 0) {
          dl->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)), at,
                       ImVec2(at.x + p.w, y + lh));
          continue;
        }
      }
      const Face f = face_of(run ? run->style : 0u);
      const ImU32 col = link >= 0 ? link_col : text_col;
      const int vtx0 = dl->VtxBuffer.Size;
      const ImFontBaked *baked = f.font == font ? nullptr : f.font->GetFontBaked(fs);
      const float f_ascent = baked ? baked->Ascent : ascent; // the face's own baseline
      // Its baseline on the line's: another family's face (code's) has another ascent.
      const float top = at.y + std::round(ascent - f_ascent);
      float x = at.x;
      for_each_drawable(f.font, p.text, [&](std::string_view s, char32_t missing) {
        const char *b = s.data(), *e = s.data() + s.size();
        const float w = width_in(f.font, b, e);
        if (missing == 0) {
          dl->AddText(f.font, fs, ImVec2(x, top), col, b, e);
          if (f.bold)
            dl->AddText(f.font, fs, ImVec2(x + bold_dx, top), col, b, e);
        } else { // a box from the x-height's top to the baseline, on whole pixels
          const float in = std::max(1.0f, std::floor(w * 0.15f));
          dl->AddRect(ImVec2(std::round(x + in), std::round(top + f_ascent * 0.3f)),
                      ImVec2(std::round(x + w - in), std::round(top + f_ascent)), col, 0.0f, 0,
                      box_line);
          if (ev.missing_glyph == 0)
            ev.missing_glyph = static_cast<std::uint32_t>(missing);
        }
        x += w;
      });
      if (f.italic) { // lean the glyphs right about the baseline
        const float base_y = top + f_ascent;
        for (int v = vtx0; v < dl->VtxBuffer.Size; ++v)
          dl->VtxBuffer[v].pos.x += (base_y - dl->VtxBuffer[v].pos.y) * 0.2f;
      }
      if (link >= 0) {
        const float uy = std::floor(at.y + ascent + std::max(1.0f, fs / 12.0f));
        dl->AddLine(ImVec2(at.x, uy), ImVec2(at.x + p.w, uy), col,
                    st > 0 ? std::max(1.5f, fs / 10.0f) : 1.0f);
      }
    }
  }
  // The paragraph's own extent, so the group (and the window) take its room.
  ImGui::SetCursorScreenPos(origin);
  ImGui::Dummy(ImVec2(std::max(1.0f, layout.width), lh * static_cast<float>(layout.lines.size())));
  ImGui::EndGroup();
  std::string shown; // §5.28 the paragraph's text, a picture as its :shortcode:
  for (const ariadne::TextRun &r : runs)
    shown += r.text;
  // Each piece's bytes in it: its run's, found in order from where that run's last piece ended (a
  // wrap drops the blanks it breaks at); a picture is its run's text; the ellipsis stands for none.
  ts.end_item(sel_item, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), shown.data(),
              shown.size(), [&](TextSelection::Layout &L) {
                std::vector<std::size_t> start(runs.size() + 1, 0), from(runs.size(), 0);
                for (std::size_t i = 0; i < runs.size(); ++i)
                  start[i + 1] = start[i] + runs[i].text.size();
                std::size_t last = 0;
                for (std::size_t li = 0; li < layout.lines.size(); ++li) {
                  const float y = origin.y + lh * static_cast<float>(li);
                  for (const ariadne::RichPiece &p : layout.lines[li].pieces) {
                    const ImVec2 at(origin.x + p.x, y);
                    if (p.run >= runs.size()) {
                      L.add_picture(last, last, at, p.w, lh);
                      continue;
                    }
                    const std::string &rt = runs[p.run].text;
                    if (p.image) {
                      L.add_picture(start[p.run], start[p.run + 1], at, p.w, lh);
                      from[p.run] = rt.size();
                      last = start[p.run + 1];
                      continue;
                    }
                    std::size_t k = rt.find(p.text, from[p.run]);
                    if (k == std::string::npos)
                      k = from[p.run];
                    const std::size_t e = std::min(k + p.text.size(), rt.size());
                    from[p.run] = e;
                    L.add_text(start[p.run] + k, start[p.run] + e, at, 0.0f, lh);
                    last = start[p.run] + e;
                  }
                }
              });
  copy_menu(shown);
  return ev;
#else
  (void)runs;
  (void)o;
  return {};
#endif
}
void ImGuiBackend::separator() { ui::Separator(); }
#ifdef CVC_ENABLE_IMGUI
void reserve_label_width(const char *label, bool in_row); // below, with the sliders
#endif
void ImGuiBackend::progress_bar(const char *label, float fraction, const std::string &overlay) {
#ifdef CVC_ENABLE_IMGUI
  // The bar fills the line but leaves the label's width, as the sliders do; the label (up to any
  // "##") follows it.
  const char *end = label ? ImGui::FindRenderedTextEnd(label) : label;
  const bool labelled = label && end != label;
  if (labelled) // past the line's room it shrinks, as a slider does (a side panel's Tiling bar)
    reserve_label_width(label, in_flow_row());
  const float width = labelled ? ImGui::CalcItemWidth() : -FLT_MIN;
  ImGui::ProgressBar(fraction, ImVec2(width, 0.f), overlay.empty() ? nullptr : overlay.c_str());
  if (labelled) {
    ImGui::SameLine(0.f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(label, end);
  }
#else
  Backend::progress_bar(label, fraction, overlay);
#endif
}
void ImGuiBackend::spinner(const char *label, double seconds, bool ascii) {
#ifdef CVC_ENABLE_IMGUI
  // An arc drawn rather than a glyph, so it turns whatever the font holds (the browser build's is
  // ASCII): three quarters of a circle a text line high, one turn a second, in the text colour
  // (dimmed by a disabled scope like any text). The label follows on the same line.
  (void)ascii;
  const float h = ImGui::GetTextLineHeight();
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImGui::Dummy(ImVec2(h, h));
  const float r = 0.5f * h - 1.5f;
  if (r > 1.f) {
    const ImVec2 c(at.x + 0.5f * h, at.y + 0.5f * h);
    const double turns = seconds > 0.0 && std::isfinite(seconds) ? std::fmod(seconds, 1.0) : 0.0;
    const float a0 = static_cast<float>(turns * 2.0 * IM_PI);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PathArcTo(c, r, a0, a0 + 1.5f * IM_PI, 24);
    dl->PathStroke(ImGui::GetColorU32(ImGuiCol_Text), ImDrawFlags_None, std::max(1.5f, 0.15f * h));
  }
  if (label && *label) {
    ImGui::SameLine(0.f, ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::TextUnformatted(label);
  }
#else
  Backend::spinner(label, seconds, ascii);
#endif
}
bool ImGuiBackend::button(const char *label) { return ui::Button(label); }

// A header cell as ImGui's TableHeadersRow draws one: under the column's own id, so two columns
// with the same label (or none) are two items.
bool ImGuiBackend::table_header(const std::string &label, int dir, bool sortable) {
#ifdef CVC_ENABLE_IMGUI
  if (!ImGui::GetCurrentTable())
    return Backend::table_header(label, dir, sortable);
  const std::string text = cvc::ariadne::table_header_text(label, dir, unicode_glyphs());
  ImGui::PushID(ImGui::TableGetColumnIndex());
  ImGui::TableHeader(text.c_str());
  const bool clicked = sortable && ImGui::IsItemClicked();
  ImGui::PopID();
  return clicked;
#else
  return Backend::table_header(label, dir, sortable);
#endif
}

#ifdef CVC_ENABLE_IMGUI
namespace {
// This frame's request for a context menu on the item just drawn: a right-click released over it
// where it went down (a right-drag opens nothing), or the Menu key or Shift+F10 while it has the
// keyboard's focus. Hovered with AllowWhenOverlappedByItem: a row's Selectable is under its cells'
// widgets.
bool item_menu_asked() {
  const ImGuiIO &io = ImGui::GetIO();
  const float slop2 = io.MouseDragThreshold * io.MouseDragThreshold;
  if (io.MouseReleased[ImGuiMouseButton_Right] &&
      io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] <= slop2 &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem |
                           ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
    return true;
  return ImGui::IsItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_Menu, false) ||
                                    (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_F10, false)));
}
bool item_enter_pressed() {
  return ImGui::IsItemFocused() && (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                    ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false));
}
} // namespace
#endif

// A selectable row: a Selectable spanning every column (SpanAllColumns: its highlight is drawn on
// the row's background, under every cell), as tall as the row's cells were last frame, under them
// (AllowOverlap: a button drawn over it takes its own clicks). The cursor goes back to the cell's
// top for its widgets, and the row's own height is measured without the Selectable, so a row that
// shrinks shrinks.
cvc::ariadne::TableRowEvent ImGuiBackend::begin_table_row(const char *id, int row,
                                                          const cvc::ariadne::TableRowOptions &o) {
#ifdef CVC_ENABLE_IMGUI
  if (!ImGui::GetCurrentTable()) {
    m_tableRows.push_back(TableRowFrame{}); // no height to keep; end_table_row pairs with it
    return Backend::begin_table_row(id, row, o);
  }
  cvc::ariadne::TableRowEvent e;
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  ImGui::PushID(id);
  TableRowFrame f;
  f.height_key = ImGui::GetID("##h");
  const float h = ImGui::GetStateStorage()->GetFloat(f.height_key, 0.0f);
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const ImVec2 max_before = win->DC.CursorMaxPos;
  f.top = at.y;
  const ImGuiSelectableFlags flags = ImGuiSelectableFlags_SpanAllColumns |
                                     ImGuiSelectableFlags_AllowOverlap |
                                     ImGuiSelectableFlags_AllowDoubleClick;
  const bool pressed = ImGui::Selectable("##row", o.select && o.selected, flags, ImVec2(0.0f, h));
  const ImGuiIO &io = ImGui::GetIO();
  if (pressed && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
    e.activated = true;
  } else if (pressed && o.select) {
    e.clicked = true;
    e.ctrl = io.KeyCtrl;
    e.shift = io.KeyShift;
  }
  if (item_enter_pressed())
    e.activated = true;
  e.context = item_menu_asked();
  ImGui::PopID();
  ImGui::SetCursorScreenPos(at);
  win->DC.CursorMaxPos = ImVec2(std::max(max_before.x, at.x), std::max(max_before.y, at.y));
  m_tableRows.push_back(f);
  return e;
#else
  return Backend::begin_table_row(id, row, o);
#endif
}

void ImGuiBackend::end_table_row() {
#ifdef CVC_ENABLE_IMGUI
  if (m_tableRows.empty())
    return;
  const TableRowFrame f = m_tableRows.back();
  m_tableRows.pop_back();
  const ImGuiTable *t = ImGui::GetCurrentTable();
  if (!t || f.height_key == 0)
    return;
  // The lowest its cells reached: the cells ended so far (RowPosY2, less its padding) and the one
  // still open (the window's cursor max, which the row began at its top).
  const float bottom =
      std::max(t->RowPosY2 - t->RowCellPaddingY, ImGui::GetCurrentWindow()->DC.CursorMaxPos.y);
  ImGui::GetStateStorage()->SetFloat(f.height_key, std::max(0.0f, bottom - f.top));
#endif
}

// A tree: one line a node, each a tree node indented by its depth (NoTreePushOnOpen: the core
// lists the children, so nothing nests here), its open state the core's (SetNextItemOpen each
// frame), opened by its arrow (OpenOnArrow) or the keyboard. A tap on its text selects it, the
// keyboard's focus moving onto it too; a double-click or Enter activates it.
cvc::ariadne::TreeEvent ImGuiBackend::tree(const char *label, const char *id,
                                           const cvc::ariadne::TreeView &view) {
  cvc::ariadne::TreeEvent e;
#ifdef CVC_ENABLE_IMGUI
  const char *hash = std::strstr(label, "##");
  const std::string caption = hash ? std::string(label, hash) : std::string(label);
  ImGui::PushID(id);
  ImGui::BeginGroup(); // one item: the widget's tooltip and on_click are over all of it
  if (!caption.empty())
    ImGui::TextUnformatted(caption.c_str());
  const ImGuiStyle &style = ImGui::GetStyle();
  bool shown = true;
  if (view.rows > 0) {
    const float height = ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(view.rows) +
                         style.FramePadding.y * 2.0f;
    shown = ImGui::BeginChild("##tree", ImVec2(-FLT_MIN, height), ImGuiChildFlags_FrameStyle);
  }
  if (shown) {
    const ImGuiIO &io = ImGui::GetIO();
    const ImGuiContext &g = *ImGui::GetCurrentContext();
    for (std::size_t i = 0; i < view.nodes.size(); ++i) {
      const cvc::ariadne::TreeNodeView &n = view.nodes[i];
      const int at = static_cast<int>(i);
      ImGui::PushID(n.id.c_str());
      ImGuiTreeNodeFlags f = ImGuiTreeNodeFlags_SpanAvailWidth | ImGuiTreeNodeFlags_OpenOnArrow |
                             ImGuiTreeNodeFlags_NoTreePushOnOpen;
      if (!n.branch)
        f |= ImGuiTreeNodeFlags_Leaf;
      if (n.selected && view.select)
        f |= ImGuiTreeNodeFlags_Selected;
      const float dx = style.IndentSpacing * static_cast<float>(std::max(0, n.depth));
      if (dx > 0.0f)
        ImGui::Indent(dx);
      ImGui::SetNextItemOpen(n.open, ImGuiCond_Always);
      const bool open =
          ImGui::TreeNodeEx("##node", f, "%s", n.label.empty() ? "(unnamed)" : n.label.c_str());
      const bool toggled = n.branch && open != n.open;
      if (toggled)
        e.toggled = at;
      // A press that went down on a branch's arrow opened or closed it: its release selects
      // nothing (the arrow's hit area is the room before the label, OpenOnArrow's).
      const bool on_arrow =
          n.branch && io.MouseClickedPos[ImGuiMouseButton_Left].x <
                          ImGui::GetItemRectMin().x + ImGui::GetTreeNodeToLabelSpacing();
      if (!toggled && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        e.activated = at;
      else if (!toggled && !on_arrow && view.select && item_clicked()) {
        e.clicked = at;
        e.ctrl = io.KeyCtrl;
        e.shift = io.KeyShift;
      } else if (view.select && g.NavCursorVisible && g.NavJustMovedToId != 0 &&
                 g.NavJustMovedToId == ImGui::GetItemID()) {
        // The arrow keys moved onto it (the nav cursor shows only after a keyboard move: a click
        // that focuses the window, whose nav lands on its first item, selects nothing).
        e.clicked = at;
        e.shift = io.KeyShift;
      }
      if (item_enter_pressed())
        e.activated = at;
      if (item_menu_asked())
        e.context = at;
      if (dx > 0.0f)
        ImGui::Unindent(dx);
      ImGui::PopID();
    }
    if (view.nodes.empty() && !view.empty.empty())
      ImGui::TextDisabled("%s", view.empty.c_str());
  }
  if (view.rows > 0)
    ImGui::EndChild();
  ImGui::EndGroup();
  ImGui::PopID();
#else
  (void)label;
  (void)id;
  (void)view;
#endif
  return e;
}

bool ImGuiBackend::view_is_phone() const {
#ifdef CVC_ENABLE_IMGUI
  return ImGui::GetCurrentContext() != nullptr && phone_view();
#else
  return false;
#endif
}

// §5.27 drawn by hand over an InvisibleButton (ImGui's own Button has no pressed-in state), at the
// size ImGui::Button would give the same content: the frame padding around the label's text, or
// around the picture.
bool ImGuiBackend::button_with(const char *label, const cvc::ariadne::ButtonLook &look) {
#ifdef CVC_ENABLE_IMGUI
  int W = 0, H = 0;
  const unsigned int tex = look.icon.empty() ? 0 : image_texture(look.icon.c_str(), W, H);
  const ImGuiStyle &st = ImGui::GetStyle();
  const char *end = ImGui::FindRenderedTextEnd(label); // the label without its ##id
  ImVec2 content = ImGui::CalcTextSize(label, end);
  if (tex != 0) {
    const float h = look.icon_h > 0.0f ? ui_px(look.icon_h) : ImGui::GetFontSize();
    content = ImVec2(h * static_cast<float>(W) / static_cast<float>(H), h);
  }
  const ImVec2 size(content.x + st.FramePadding.x * 2.0f, content.y + st.FramePadding.y * 2.0f);
  const bool clicked = ImGui::InvisibleButton(label, size);
  const ImRect r(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  const bool held = ImGui::IsItemActive();
  const bool hovered = ImGui::IsItemHovered();
  ImDrawList *dl = ImGui::GetWindowDrawList();
  // One step of the bevel: a device pixel's worth of the UI's scale, at least one.
  const float e = std::max(1.0f, std::floor(ui_px(1.0f)));
  const float round = st.FrameRounding;
  const auto shade = [](ImVec4 c, float k) {
    return ImGui::GetColorU32(ImVec4(c.x * k, c.y * k, c.z * k, c.w));
  };
  const ImVec4 base = st.Colors[held      ? ImGuiCol_ButtonActive
                                : hovered ? ImGuiCol_ButtonHovered
                                          : ImGuiCol_Button];
  const ImU32 light = ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 0.35f));
  const ImU32 dark = ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.65f));
  const ImU32 deep = ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.85f));
  const float e2 = 2.0f * e;
  ImVec2 nudge(0.0f, 0.0f);
  ImU32 tint = IM_COL32_WHITE;
  if (look.selected) {
    // Pressed in, and plainly so where a picture covers most of the face: a deep shadow two steps
    // wide along the top and left, the light along the bottom and right, the face lit in the
    // active colour (opaque), and the content two steps down and to the right, a picture a shade
    // darker, as if in the button's shadow.
    const ImVec4 a = st.Colors[ImGuiCol_ButtonActive];
    dl->AddRectFilled(r.Min, r.Max, light, round);
    dl->AddRectFilled(r.Min, r.Max - ImVec2(e, e), deep, round);
    dl->AddRectFilled(r.Min + ImVec2(e2, e2), r.Max - ImVec2(e, e),
                      shade(ImVec4(a.x, a.y, a.z, 1.0f), hovered ? 1.0f : 0.85f), round);
    nudge = ImVec2(e2, e2);
    tint = ImGui::GetColorU32(ImVec4(0.8f, 0.8f, 0.8f, 1.0f));
  } else {
    // Raised: the light along the top and left, a shadow two steps wide along the bottom and
    // right.
    dl->AddRectFilled(r.Min, r.Max, dark, round);
    dl->AddRectFilled(r.Min, r.Max - ImVec2(e2, e2), light, round);
    dl->AddRectFilled(r.Min + ImVec2(e, e), r.Max - ImVec2(e2, e2), ImGui::GetColorU32(base),
                      round);
    if (held)
      nudge = ImVec2(e2, e2);
  }
  ImGui::RenderNavCursor(r, ImGui::GetItemID());
  const ImVec2 at = r.Min + st.FramePadding + nudge;
  if (tex != 0)
    dl->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)), at, at + content,
                 ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), tint);
  else
    ImGui::RenderTextClipped(at, r.Max + nudge - st.FramePadding, label, end, &content,
                             ImVec2(0.5f, 0.5f), &r);
  return clicked;
#else
  (void)look;
  return button(label);
#endif
}
bool ImGuiBackend::menu_item_action(const char *label) {
  const bool clicked = ui::MenuItemClicked(label);
  probe_menu_item(label);
  copy_menu(label ? label : "", true); // §5.28 only one next_item_copy gave a menu
  return clicked;
}
#ifdef CVC_ENABLE_IMGUI
namespace {
// ARIADNE_SHELL.md 4.9 a menu line's icon over the room held open at `at` (a line square): the
// picture `tex` (W x H) at its own shape, else `letter` on a tile coloured by the letter, so an
// application keeps the same one from run to run.
void draw_menu_look(ImDrawList *dl, const ImVec2 &at, unsigned int tex, int W, int H,
                    const std::string &letter) {
  const float h = ImGui::GetFontSize();
  const ImU32 tint = ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)); // dimmed when disabled
  if (tex != 0 && W > 0 && H > 0) {
    // At its own shape, fitted in the square (an application's icon is square; a picture may not
    // be).
    const float k = h / static_cast<float>(std::max(W, H));
    const ImVec2 size(static_cast<float>(W) * k, static_cast<float>(H) * k);
    const ImVec2 p = at + ImVec2((h - size.x) * 0.5f, (h - size.y) * 0.5f);
    dl->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)), p, p + size,
                 ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f), tint);
    return;
  }
  unsigned hash = 2166136261u;
  for (const char c : letter)
    hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u;
  float r = 0.0f, g = 0.0f, b = 0.0f;
  ImGui::ColorConvertHSVtoRGB(static_cast<float>(hash % 360u) / 360.0f, 0.45f, 0.62f, r, g, b);
  const float inset = std::max(1.0f, std::floor(h * 0.06f));
  dl->AddRectFilled(at + ImVec2(inset, inset), at + ImVec2(h - inset, h - inset),
                    ImGui::GetColorU32(ImVec4(r, g, b, 1.0f)), h * 0.2f);
  const ImVec2 ts = ImGui::CalcTextSize(letter.c_str());
  dl->AddText(at + ImVec2((h - ts.x) * 0.5f, (h - ts.y) * 0.5f),
              ImGui::GetColorU32(ImVec4(1.0f, 1.0f, 1.0f, 1.0f)), letter.c_str());
}
// A run of spaces at least a line wide: it holds a menu line's icon column open.
std::string menu_icon_room() {
  const float h = ImGui::GetFontSize();
  const float space = std::max(1.0f, ImGui::CalcTextSize(" ").x);
  return std::string(static_cast<std::size_t>(std::ceil(h / space)), ' ');
}
} // namespace
#endif

bool ImGuiBackend::menu_item_with(const char *label, const cvc::ariadne::MenuItemLook &look) {
#ifdef CVC_ENABLE_IMGUI
  int W = 0, H = 0;
  const unsigned int tex = look.icon.empty() ? 0 : image_texture(look.icon.c_str(), W, H);
  const bool drawn = (tex != 0 && W > 0 && H > 0) || !look.letter.empty();
  // SH19c its shortcut in ImGui's shortcut column (drawn dimmed already); shadowed, in parentheses.
  const std::string shortcut =
      look.shortcut.empty() || !look.shortcut_shadowed ? look.shortcut : "(" + look.shortcut + ")";
  if (!drawn && shortcut.empty())
    return menu_item_action(label);
  // ImGui's menu item has an icon column before the label (MenuItemEx's `icon`, a text): a run of
  // spaces at least a line wide holds it open, and the picture is drawn over it, a line square.
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const bool clicked = ImGui::MenuItemEx(label, drawn ? menu_icon_room().c_str() : nullptr,
                                         shortcut.empty() ? nullptr : shortcut.c_str());
  probe_menu_item(label);
  copy_menu(label ? label : "", true); // §5.28 as menu_item_action
  if (drawn && ImGui::IsItemVisible())
    draw_menu_look(ImGui::GetWindowDrawList(), at, tex, W, H, look.letter);
  return clicked;
#else
  (void)look;
  return menu_item_action(label);
#endif
}

// ARIADNE_SHELL.md 4.9 (SH19) a submenu's row with its icon, in BeginMenuEx's icon column; and
// (ARIADNE_SHELL_SH20.md F2) the attention mark, a dot after its label, outside the label.
bool ImGuiBackend::begin_menu_with(const char *label, const cvc::ariadne::MenuItemLook &look) {
#ifdef CVC_ENABLE_IMGUI
  int W = 0, H = 0;
  const unsigned int tex = look.icon.empty() ? 0 : image_texture(look.icon.c_str(), W, H);
  const bool drawn = (tex != 0 && W > 0 && H > 0) || !look.letter.empty();
  if (!drawn && !look.attention)
    return begin_menu(label);
  // The row's window's draw list, taken before BeginMenuEx: open, it makes the popup the window
  // drawn into. The icon goes over the row's highlight, as menu_item_with's does.
  const ImVec2 at = ImGui::GetCursorScreenPos();
  ImDrawList *dl = ImGui::GetWindowDrawList();
  const bool in_bar = ImGui::GetCurrentWindow()->DC.LayoutType == ImGuiLayoutType_Horizontal;
  const bool open = ImGui::BeginMenuEx(label, drawn ? menu_icon_room().c_str() : nullptr);
  probe_menu_item(label);
  const ImRect row(GImGui->LastItemData.Rect);
  if (drawn)
    draw_menu_look(dl, at, tex, W, H, look.letter);
  if (look.attention) { // in the bar, in the gap after its title; in a menu, before its arrow
    const float r = std::max(2.0f, ImGui::GetFontSize() * 0.17f);
    const float x = in_bar ? row.Max.x + r + 1.0f : row.Max.x - ImGui::GetFontSize() * 1.25f - r;
    dl->AddCircleFilled(ImVec2(x, row.Min.y + r + 2.0f), r,
                        ImGui::GetColorU32(ImGuiCol_PlotHistogram));
  }
  return open;
#else
  (void)look;
  return begin_menu(label);
#endif
}
int ImGuiBackend::menu_icon_px() const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext() == nullptr)
    return 16;
  const float scale = std::max(1.0f, ImGui::GetIO().DisplayFramebufferScale.y);
  return std::max(1, static_cast<int>(std::lround(ImGui::GetFontSize() * scale)));
#else
  return 0;
#endif
}
// §4.6 widget on_click: was the last-submitted item clicked (left button, released over it)? Works
// for any item ImGui submitted this frame — the walk queries it right after drawing the widget.
// Guarded like the other raw-ImGui calls: without imgui the overlay is inert, so no widget clicks.
bool ImGuiBackend::item_clicked() {
#ifdef CVC_ENABLE_IMGUI
  if (m_groupHitId != 0 && ImGui::GetItemID() == m_groupHitId)
    return m_groupHit; // an item group: its button's tap (end_item_group)
  // A tap, as an item group's is: the button released over the item it went down on, the pointer
  // not dragged further than ImGui's drag threshold. Not IsItemClicked, which is the press: a
  // finger landing on a picture or a video to scroll a feed pressed it, so its on_click ran (the
  // viewer opened, the video paused) before the drag became a scroll (TouchScroll). A tap moves
  // nothing, so the item still holds the point where the button went down.
  const ImGuiIO &io = ImGui::GetIO();
  if (!io.MouseReleased[ImGuiMouseButton_Left] ||
      !ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem))
    return false;
  const ImRect r(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());
  const float slop = io.MouseDragThreshold;
  return r.Contains(io.MouseClickedPos[ImGuiMouseButton_Left]) &&
         io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] <= slop * slop;
#else
  return false;
#endif
}
// §4.6 widget on_hover: is the pointer over the last-submitted item this frame? Plain
// IsItemHovered() (NOT the AllowWhenDisabled variant the tooltip path uses) so a disabled widget
// reports no hover and its on_hover never fires. Continuous — true every frame the pointer is over
// the item.
bool ImGuiBackend::item_hovered() {
#ifdef CVC_ENABLE_IMGUI
  // An item group: the pointer is over it, whether or not a widget inside it is held.
  if (m_groupHitId != 0 && ImGui::GetItemID() == m_groupHitId)
    return ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);
  return ImGui::IsItemHovered();
#else
  return false;
#endif
}
// §5.13 an autoplaying video plays while its picture shows: not scrolled out of its window's view.
bool ImGuiBackend::item_visible() {
#ifdef CVC_ENABLE_IMGUI
  return ImGui::IsItemVisible();
#else
  return true;
#endif
}
// §5.11 the width left on the line, in the document's px. A window that fits its content has the
// width its widest row makes (last frame's), so a picture that takes all of it keeps it as it is;
// `at_least` keeps a window holding little else from fitting the picture to nothing.
float ImGuiBackend::available_width(float at_least) const {
#ifdef CVC_ENABLE_IMGUI
  const float scale = ui_px(1.0f);
  const float avail = ImGui::GetContentRegionAvail().x / (scale > 0.0f ? scale : 1.0f);
  const bool fit = (ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
  return fit ? ImMax(avail, at_least) : ImMax(avail, 1.0f);
#else
  (void)at_least;
  return 0.0f;
#endif
}
// §4.6 widget on_drag: is the last item being actively dragged this frame? IsItemActive() is true
// while the item holds the mouse capture (press-and-hold begun on it); gating on IsMouseDragging()
// restricts firing to frames where the pointer is actually moving past the drag threshold, so a
// plain press without motion does not fire on_drag (that is on_click's job). The core asks only
// for a widget whose document handles its drag, so a finger's drag on it is never a scroll
// (keepTouchDrag), here and for its on_drag_start / on_drag_end below.
bool ImGuiBackend::item_dragged() {
#ifdef CVC_ENABLE_IMGUI
  cvc::gl::keepTouchDrag();
  return ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left);
#else
  return false;
#endif
}
// §4.6 on_drag_start / on_drag_end: the activate/deactivate edges of the last item —
// IsItemActivated fires the frame a press/drag begins on it, IsItemDeactivated the frame it
// releases.
bool ImGuiBackend::item_drag_started() {
#ifdef CVC_ENABLE_IMGUI
  cvc::gl::keepTouchDrag();
  return ImGui::IsItemActivated();
#else
  return false;
#endif
}
bool ImGuiBackend::item_drag_ended() {
#ifdef CVC_ENABLE_IMGUI
  cvc::gl::keepTouchDrag();
  return ImGui::IsItemDeactivated();
#else
  return false;
#endif
}
// §4.6 event scope: the last item's pointer state for a widget handler's `event` dict. x/y are the
// pointer in the item's content-rect-local pixels (GetMousePos - GetItemRectMin), dx/dy the left-
// button drag delta this gesture, button the 1-based button (left=1) or 0 if none is down.
bool ImGuiBackend::item_pointer(float &x, float &y, float &dx, float &dy, int &button) {
#ifdef CVC_ENABLE_IMGUI
  const ImVec2 mouse = ImGui::GetMousePos();
  const ImVec2 origin = ImGui::GetItemRectMin();
  x = mouse.x - origin.x;
  y = mouse.y - origin.y;
  const ImVec2 drag = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left);
  dx = drag.x;
  dy = drag.y;
  button = ImGui::IsMouseDown(ImGuiMouseButton_Left)     ? 1
           : ImGui::IsMouseDown(ImGuiMouseButton_Right)  ? 2
           : ImGui::IsMouseDown(ImGuiMouseButton_Middle) ? 3
                                                         : 0;
  return true;
#else
  x = y = dx = dy = 0.0f;
  button = 0;
  return false;
#endif
}

ariadne::BoolEdit ImGuiBackend::menu_item_toggle(const char *label, bool current) {
  const bool next = ui::MenuItemToggle(label, current); // discrete: commit immediately
  probe_menu_item(label);
  const bool changed = next != current;
  return {changed, changed, next};
}

ariadne::BoolEdit ImGuiBackend::checkbox(const char *label, bool current) {
  const bool next = ui::CheckboxValue(label, current); // discrete: commit immediately
  const bool changed = next != current;
  return {changed, changed, next};
}

#ifdef CVC_ENABLE_IMGUI
namespace {
// A slider's end as ImGui takes it. Past half its type's range ImGui asserts, which ends the
// process, and a document's lo: and hi: (or a bound key's range) may be any number.
float slider_end(double v) {
  constexpr double most = static_cast<double>(FLT_MAX) / 2.0;
  return std::isnan(v) ? 0.0f : static_cast<float>(std::clamp(v, -most, most));
}
int slider_end(int v) { return std::clamp(v, INT_MIN / 2, INT_MAX / 2); }
} // namespace

// Keep a slider / input / combo / colour widget's TRAILING label from clipping in a narrow window.
// ImGui lays a labeled widget out as [frame of CalcItemWidth()][ItemInnerSpacing][label]; the
// default item width (~65% of the content region) leaves only the remainder for the label, so a
// long label ("Bake interval (frames)") runs past the right edge of a slim panel. When that would
// happen, shrink JUST the next item so [frame][spacing][label] fits the content region — floored so
// the frame stays grabbable. When the label already fits at the default width (a roomy panel /
// short label), ImGui's default is left untouched, so this never narrows a slider that was fine.
//
// In a table cell the widget always fills the cell instead. The default (~65% of the cell) feeds
// back into an auto-width column, which ImGui re-fits to its content each frame: the column shrank
// to 65% of itself every frame until the 48 px floor snapped it back, so the slider never held a
// width long enough to be dragged.
//
// In a row of widgets side by side (a player's Play, seek slider and Mute) the widget takes at most
// the 16 font sizes ImGui gives an auto-resizing window's items, so the cells after it keep their
// room: filling the line, as in a table cell, pushed them out of the window.
void reserve_label_width(const char *label, bool in_row) {
  const ImGuiStyle &style = ImGui::GetStyle();
  const float labelW = ImGui::CalcTextSize(label, nullptr, /*hide_text_after_double_hash=*/true).x;
  const ImGuiWindow *win = ImGui::GetCurrentWindow();
  if (in_row) {
    const float room = (win->Flags & ImGuiWindowFlags_AlwaysAutoResize)
                           ? FLT_MAX
                           : ImGui::GetContentRegionAvail().x;
    const float fit = ImMin(room, 16.0f * ImGui::GetFontSize()) - style.ItemInnerSpacing.x - labelW;
    ImGui::SetNextItemWidth(ImMax(fit, 48.0f));
    return;
  }
  // A window that fits its widgets grows to the label instead -- and shrinking the frame to the
  // window's width there would only shrink the window with it, frame after frame. It grows only as
  // far as the view's edge, though, which on a phone is near: ImGui gives such a window's widgets
  // 16 lines' width, most of a phone's at its UI size. There the frame leaves the label room up to
  // the widest the window can be -- bounded by the view, not the window, so it stays put frame
  // after frame. ImGui fits a window no wider than the view less its safe-area padding each side.
  if (win->Flags & ImGuiWindowFlags_AlwaysAutoResize) {
    const ImGuiViewport *vp = ImGui::GetMainViewport();
    const float widest = ImMin(vp->WorkPos.x + vp->WorkSize.x - win->Pos.x,
                               vp->WorkSize.x - 2.0f * style.DisplaySafeAreaPadding.x);
    const float most = widest - (win->DC.CursorPos.x - win->Pos.x) - style.WindowPadding.x -
                       (win->ScrollbarY ? style.ScrollbarSize : 0.0f);
    const float fit = most - style.ItemInnerSpacing.x - labelW;
    if (fit < ImGui::CalcItemWidth())
      ImGui::SetNextItemWidth(ImMax(fit, 48.0f));
    return;
  }
  const float avail = ImGui::GetContentRegionAvail().x;
  const float fit = avail - style.ItemInnerSpacing.x - labelW;
  if (ImGui::GetCurrentTable() != nullptr || fit < ImGui::CalcItemWidth())
    ImGui::SetNextItemWidth(ImMax(fit, 48.0f)); // floor: a still-usable slider/drag handle
}
#endif

ariadne::IntEdit ImGuiBackend::slider_int(const char *label, const char *key, int current, int lo,
                                          int hi) {
#ifdef CVC_ENABLE_IMGUI
  int &v = *cache_int(key, current, ImGui::IsAnyItemActive());
  reserve_label_width(label, in_flow_row());
  const bool changed = ImGui::SliderInt(label, &v, slider_end(lo), slider_end(hi));
  const bool committed = ImGui::IsItemDeactivatedAfterEdit(); // the drag ended
  return {changed, committed, v};
#else
  (void)label;
  (void)key;
  (void)lo;
  (void)hi;
  return {false, false, current};
#endif
}

namespace {
ariadne::DoubleEdit imgui_slider_double(const char *label, const char *key, double current,
                                        double lo, double hi, const char *fmt, bool log,
                                        bool in_row) {
#ifdef CVC_ENABLE_IMGUI
  float &v = *cache_float(key, static_cast<float>(current), ImGui::IsAnyItemActive());
  reserve_label_width(label, in_row);
  const bool changed =
      ImGui::SliderFloat(label, &v, slider_end(lo), slider_end(hi), fmt,
                         log ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None);
  const bool committed = ImGui::IsItemDeactivatedAfterEdit();
  return {changed, committed, static_cast<double>(v)};
#else
  (void)label;
  (void)key;
  (void)lo;
  (void)hi;
  (void)fmt;
  (void)log;
  (void)in_row;
  return {false, false, current};
#endif
}
} // namespace

ariadne::DoubleEdit ImGuiBackend::slider_double(const char *label, const char *key, double current,
                                                double lo, double hi, const char *fmt) {
  return imgui_slider_double(label, key, current, lo, hi, fmt, false, in_flow_row());
}

ariadne::DoubleEdit ImGuiBackend::slider_double_log(const char *label, const char *key,
                                                    double current, double lo, double hi,
                                                    const char *fmt) {
  return imgui_slider_double(label, key, current, lo, hi, fmt, true, in_flow_row());
}

ariadne::IndexEdit ImGuiBackend::combo(const char *label, int current_index,
                                       const std::vector<std::string> &options) {
  ariadne::IndexEdit e;
  e.index = current_index;
  if (options.empty())
    return e;
#ifdef CVC_ENABLE_IMGUI
  const int idx =
      (current_index >= 0 && current_index < static_cast<int>(options.size())) ? current_index : 0;
  reserve_label_width(label, in_flow_row());
  if (ImGui::BeginCombo(label, options[idx].c_str())) {
    for (std::size_t i = 0; i < options.size(); ++i) {
      const bool sel = (static_cast<int>(i) == idx);
      if (ImGui::Selectable(options[i].c_str(), sel)) { // discrete: commit on pick
        e.index = static_cast<int>(i);
        e.changed = true;
        e.committed = true;
      }
      if (sel)
        ImGui::SetItemDefaultFocus();
    }
    ImGui::EndCombo();
  }
#else
  (void)label;
#endif
  return e;
}

// The caption first (the part before any "##" id suffix), then one radio button per option, on
// the caption's line for a row. Each option's id is scoped by the label, so two radios may share
// option names.
ariadne::IndexEdit ImGuiBackend::radio(const char *label, int current_index,
                                       const std::vector<std::string> &options, bool row) {
  return radio_options(label, current_index, options, row, nullptr);
}

ariadne::IndexEdit ImGuiBackend::radio_colored(const char *label, int current_index,
                                               const std::vector<std::string> &options, bool row,
                                               const std::vector<ariadne::ItemColor> &colors) {
  return radio_options(label, current_index, options, row, &colors);
}

ariadne::IndexEdit ImGuiBackend::radio_options(const char *label, int current_index,
                                               const std::vector<std::string> &options, bool row,
                                               const std::vector<ariadne::ItemColor> *colors) {
  ariadne::IndexEdit e;
  e.index = current_index;
  if (options.empty())
    return e;
#ifdef CVC_ENABLE_IMGUI
  const char *hash = std::strstr(label, "##");
  const std::string caption = hash ? std::string(label, hash) : std::string(label);
  ImGui::PushID(label);
  if (!caption.empty())
    ImGui::TextUnformatted(caption.c_str());
  for (std::size_t i = 0; i < options.size(); ++i) {
    if (row && (i > 0 || !caption.empty()))
      ImGui::SameLine();
    ImGui::PushID(static_cast<int>(i));
    // §5.26 the option's colour: its label, and the dot that marks it picked.
    const ariadne::ItemColor *c =
        colors && i < colors->size() && (*colors)[i].set ? &(*colors)[i] : nullptr;
    if (c) {
      const ImVec4 col(c->rgb[0], c->rgb[1], c->rgb[2], 1.0f);
      ImGui::PushStyleColor(ImGuiCol_Text, col);
      ImGui::PushStyleColor(ImGuiCol_CheckMark, col);
    }
    if (ImGui::RadioButton(options[i].c_str(), static_cast<int>(i) == current_index)) {
      e.index = static_cast<int>(i); // discrete: commit on pick
      e.changed = true;
      e.committed = true;
    }
    if (c)
      ImGui::PopStyleColor(2);
    ImGui::PopID();
  }
  ImGui::PopID();
#else
  (void)label;
  (void)row;
  (void)colors;
#endif
  return e;
}

ariadne::IndexEdit ImGuiBackend::tab_bar(const char *label, const char *id, int current,
                                         const std::vector<std::string> &labels) {
  ariadne::IndexEdit e;
  e.index = current;
  if (labels.empty())
    return e;
#ifdef CVC_ENABLE_IMGUI
  const char *hash = std::strstr(label, "##");
  const std::string caption = hash ? std::string(label, hash) : std::string(label);
  if (!caption.empty())
    ImGui::TextUnformatted(caption.c_str());
  // A selection that is not the one last asked for came from outside (the key was written, or
  // this is the bar's first frame): select it. ImGui applies it on a later frame, so a different
  // tab shown meanwhile is not the user's pick.
  auto told = m_tabSelected.find(id);
  const bool force = told == m_tabSelected.end() || told->second != current;
  int shown = -1;
  // The bar fits the line's visible room. ImGui spans it to the window's work rect, which runs
  // under a vertical scroll bar (and, in a window that scrolls sideways, as wide as last frame's
  // content), and tabs that cannot shrink into it scroll there, their arrows hidden; the tabs
  // scrolled out of the bar are not the line's width either. Else a flowing row (§5.8) sees the
  // bar's cell run past its room and moves it to the next line for good (volume_grid's side
  // panel, its Contours page taller than the window, below the views).
  ImGuiWindow *win = ImGui::GetCurrentWindow();
  const float work_right = win->WorkRect.Max.x;
  const float visible_right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  const float widest_before = win->DC.CursorMaxPos.x;
  if (visible_right < work_right)
    win->WorkRect.Max.x = visible_right;
  if (ImGui::BeginTabBar(id)) {
    for (std::size_t i = 0; i < labels.size(); ++i) {
      const ImGuiTabItemFlags flags = force && static_cast<int>(i) == current
                                          ? ImGuiTabItemFlags_SetSelected
                                          : ImGuiTabItemFlags_None;
      // The label shows; "###<i>" keeps two tabs of the same title apart.
      const std::string tab = labels[i] + "###tab" + std::to_string(i);
      if (ImGui::BeginTabItem(tab.c_str(), nullptr, flags)) {
        shown = static_cast<int>(i);
        ImGui::EndTabItem();
      }
    }
    ImGui::EndTabBar();
  }
  win->WorkRect.Max.x = work_right;
  win->DC.CursorMaxPos.x = std::max(widest_before, std::min(win->DC.CursorMaxPos.x, visible_right));
  if (force) {
    m_tabSelected[id] = current;
  } else if (shown >= 0 && shown != current) {
    e.index = shown;
    e.changed = true;
    e.committed = true;
    m_tabSelected[id] = shown;
  }
#else
  (void)label;
  (void)id;
#endif
  return e;
}

ariadne::ListEdit ImGuiBackend::list(const char *label, const char *id, int current,
                                     const std::vector<std::string> &items,
                                     const ariadne::ListOptions &o) {
  ariadne::ListEdit e;
  e.index = current;
#ifdef CVC_ENABLE_IMGUI
  const char *hash = std::strstr(label, "##");
  const std::string caption = hash ? std::string(label, hash) : std::string(label);
  ImGui::PushID(id);
  if (!caption.empty())
    ImGui::TextUnformatted(caption.c_str());
  const ImGuiStyle &style = ImGui::GetStyle();
  const float height = ImGui::GetTextLineHeightWithSpacing() * static_cast<float>(o.rows) +
                       style.FramePadding.y * 2.0f;
  if (ImGui::BeginListBox("##rows", ImVec2(-FLT_MIN, height))) {
    for (std::size_t i = 0; i < items.size(); ++i) {
      ImGui::PushID(static_cast<int>(i));
      const bool on = static_cast<int>(i) == current;
      if (ImGui::Selectable(items[i].empty() ? "(unnamed)" : items[i].c_str(), on) && !on) {
        e.selected = true;
        e.index = static_cast<int>(i);
      }
      if (on && ImGui::IsWindowAppearing())
        ImGui::SetScrollHereY();
      ImGui::PopID();
    }
    ImGui::EndListBox();
  }
  if (o.add && ImGui::Button("Add"))
    e.add = true;
  if (o.remove) {
    if (o.add)
      ImGui::SameLine();
    ImGui::BeginDisabled(current < 0);
    if (ImGui::Button("Remove"))
      e.remove = true;
    ImGui::EndDisabled();
  }
  ImGui::PopID();
#else
  (void)label;
  (void)id;
  (void)items;
  (void)o;
#endif
  return e;
}

void ImGuiBackend::focus_next_widget() {
#ifdef CVC_ENABLE_IMGUI
  ImGui::SetKeyboardFocusHere(); // the next widget submitted
#endif
}

ariadne::StringEdit ImGuiBackend::input_text(const char *label, const char *key,
                                             const std::string &current, bool masked) {
#ifdef CVC_ENABLE_IMGUI
  // Hold the in-progress text across frames keyed by `key`; follow external writes (script / config
  // / replicated peer) while no field is being edited, exactly like cache_int/cache_float.
  std::string &buf = m_textEdits[key];
  if (!ImGui::IsAnyItemActive())
    buf = current;
  ContextMenus &cm = context_menus();
  const ImGuiID id = ImGui::GetID(label);
  FieldAction *act = cm.field_action(id); // §5.28 what its context menu asked of it
  InputTextStr ud{&buf, act, true};
  reserve_label_width(label, in_flow_row());
  // EnterReturnsTrue commits on Enter (a chat box's send); IsItemDeactivatedAfterEdit commits on
  // focus-leave; CallbackResize lets the std::string grow past its initial capacity as typed.
  // Password: ImGui draws a mask and refuses to copy the text out.
  const bool entered =
      ImGui::InputText(label, buf.data(), buf.capacity() + 1,
                       ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackResize |
                           (masked ? ImGuiInputTextFlags_Password : 0) |
                           (act ? ImGuiInputTextFlags_CallbackAlways : 0),
                       input_text_resize, &ud);
  m_fieldKeyboard = ImGui::IsItemActive(); // being typed into (ARIADNE_SHELL.md 4.6)
  cm.field_menu(id, buf, masked, false);
  const bool committed = entered || ImGui::IsItemDeactivatedAfterEdit();
  // Enter or keypad Enter (ImGui takes both): §5.10 the form's default button presses
  return {buf != current, committed, buf, entered};
#else
  (void)label;
  (void)key;
  (void)masked;
  return {false, false, current};
#endif
}

#ifdef CVC_ENABLE_IMGUI
namespace {
// S cut to at most MAX bytes, at a UTF-8 character boundary.
void truncate_utf8(std::string &s, std::size_t max) {
  if (s.size() <= max)
    return;
  std::size_t n = max;
  while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80)
    --n;
  s.resize(n);
}
} // namespace

#endif

ariadne::MessageEdit ImGuiBackend::message_input(const char *label, const char *key,
                                                 const std::string &current,
                                                 const ariadne::MessageInputOptions &o) {
  ariadne::MessageEdit out;
#ifdef CVC_ENABLE_IMGUI
  MessageField &f = m_messageFields[key];
  // Live (the core writes each change): a draft in state the field did not report is the
  // document's own (a completion), which it takes even while it is being edited.
  const bool external = o.live && current != f.reported && current != f.text;
  if ((!ImGui::IsAnyItemActive() && !f.refocus) || external)
    f.text = current; // follow the draft in state while nothing is being edited
  const ImGuiStyle &st = ImGui::GetStyle();
  const char *end = label ? ImGui::FindRenderedTextEnd(label) : label;
  const bool labelled = label && end != label;
  // A send button sits on the field's right, so the field leaves it room.
  const float send_w = o.send.empty() ? 0.0f
                                      : ImGui::CalcTextSize(o.send.c_str()).x +
                                            2.0f * st.FramePadding.x + st.ItemInnerSpacing.x;
  const float width = labelled        ? ImGui::CalcItemWidth() - send_w
                      : send_w > 0.0f ? ImMax(ImGui::GetContentRegionAvail().x - send_w, 1.0f)
                                      : -FLT_MIN;
  ImGui::PushID(label ? label : "message");
  if (external) // the field being edited shows the new text, the cursor after it
    if (ImGuiInputTextState *s = ImGui::GetInputTextState(ImGui::GetID("##message")))
      s->ReloadUserBufAndMoveToEnd();
  if (f.refocus) {
    ImGui::SetKeyboardFocusHere();
    f.refocus = false;
  }
  ContextMenus &cm = context_menus();
  const ImGuiID id = ImGui::GetID("##message");
  FieldAction *act = cm.field_action(id); // §5.28 what its context menu asked of it
  const ImGuiInputTextFlags menu_flags = act ? ImGuiInputTextFlags_CallbackAlways : 0;
  InputTextStr ud{&f.text, act, !o.multiline};
  bool entered = false;
  if (o.multiline) {
    // As tall as the wrapped text, from one line to max_lines, then it scrolls.
    const float inner = (width > 0.0f ? width : ImGui::GetContentRegionAvail().x) -
                        2.0f * st.FramePadding.x - st.ScrollbarSize;
    const float lh = ImGui::GetTextLineHeight();
    float th = f.text.empty() ? lh : ImGui::CalcTextSize(f.text.c_str(), nullptr, false, inner).y;
    if (!f.text.empty() && f.text.back() == '\n')
      th += lh; // the caret's line after a trailing newline
    const float rows = ImClamp(std::floor(th / lh + 0.5f), 1.0f,
                               static_cast<float>(o.max_lines < 1 ? 1 : o.max_lines));
    entered = ImGui::InputTextMultiline(
        "##message", f.text.data(), f.text.capacity() + 1,
        ImVec2(width, rows * lh + 2.0f * st.FramePadding.y),
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CtrlEnterForNewLine |
            ImGuiInputTextFlags_WordWrap | ImGuiInputTextFlags_NoHorizontalScroll |
            ImGuiInputTextFlags_CallbackResize | menu_flags,
        input_text_resize, &ud);
  } else {
    ImGui::SetNextItemWidth(width);
    entered = ImGui::InputText("##message", f.text.data(), f.text.capacity() + 1,
                               ImGuiInputTextFlags_EnterReturnsTrue |
                                   ImGuiInputTextFlags_CallbackResize | menu_flags,
                               input_text_resize, &ud);
  }
  cm.field_menu(id, f.text, false, o.multiline);
  const bool active = ImGui::IsItemActive();
  const bool left = ImGui::IsItemDeactivatedAfterEdit();
  m_fieldKeyboard = active; // being typed into (ARIADNE_SHELL.md 4.6)
  if (f.text.empty() && !active && !o.hint.empty())
    ImGui::GetWindowDrawList()->AddText(ImVec2(ImGui::GetItemRectMin().x + st.FramePadding.x,
                                               ImGui::GetItemRectMin().y + st.FramePadding.y),
                                        ImGui::GetColorU32(ImGuiCol_TextDisabled), o.hint.c_str());
  if (!o.send.empty()) { // as Enter: it sends, and the focus goes back to the field
    ImGui::SameLine(0.0f, st.ItemInnerSpacing.x);
    if (ImGui::Button(o.send.c_str()))
      entered = true;
  }
  ImGui::PopID();
  if (labelled) {
    ImGui::SameLine(0.f, st.ItemInnerSpacing.x);
    ImGui::TextUnformatted(label, end);
  }
  if (o.max_length > 0)
    truncate_utf8(f.text, static_cast<std::size_t>(o.max_length));
  if (entered) {
    // Sent, unless there is nothing but blanks; either way the focus comes back next frame.
    if (f.text.find_first_not_of(" \t\r\n") != std::string::npos) {
      out.submitted = true;
      out.value = f.text;
      f.text.clear();
    }
    f.refocus = true;
  } else {
    out.committed = left;
    out.value = f.text;
  }
  out.changed = f.text != current;
  f.reported = out.submitted ? std::string() : f.text;
#else
  (void)label;
  (void)key;
  (void)o;
  out.value = current;
#endif
  return out;
}

ariadne::TextViewEvent ImGuiBackend::text_view(const char *label, const char *key,
                                               const std::string &text,
                                               const ariadne::TextViewOptions &o) {
  ariadne::TextViewEvent ev;
#ifdef CVC_ENABLE_IMGUI
  std::shared_ptr<TextViewState> &sp = m_textViews[key];
  if (!sp)
    sp = std::make_shared<TextViewState>();
  TextViewState &v = *sp;
  const ImGuiStyle &st = ImGui::GetStyle();
  ImGuiWindow *host = ImGui::GetCurrentWindow();
  const bool fit = (host->Flags & ImGuiWindowFlags_AlwaysAutoResize) != 0;
  const float lh = ImGui::GetTextLineHeightWithSpacing();
  // A window that fits its content has no space to fill: 12 lines, 28 font sizes wide.
  const float w = fit ? 28.0f * ImGui::GetFontSize() : ImGui::GetContentRegionAvail().x;
  float h = o.height > 0.0f ? o.height
            : fit           ? 12.0f * lh + 2.0f * st.WindowPadding.y
                            : ImGui::GetContentRegionAvail().y - v.below;
  h = ImMax(h, 3.0f * lh + 2.0f * st.WindowPadding.y);
  const float wrap_w =
      o.wrap ? ImMax(w - 2.0f * st.WindowPadding.x - st.ScrollbarSize, 16.0f) : -1.0f;

  // The layout, redone when the text or the width changes. Lines added above (an older page)
  // move the scroll by their height, so what is in view stays put; another text altogether (a
  // channel switch) starts at its bottom.
  if (text != v.text) {
    const float old_total = v.tops.empty() ? 0.0f : v.tops.back();
    const bool grew = !v.text.empty() && text.size() > v.text.size();
    const bool prepended =
        grew && text.compare(text.size() - v.text.size(), v.text.size(), v.text) == 0;
    const bool appended = grew && !prepended && text.compare(0, v.text.size(), v.text) == 0;
    v.text = text;
    v.layout(wrap_w);
    v.reported = false;
    if (prepended) // still on its way to the bottom: it goes on there
      v.target = v.target == FLT_MAX
                     ? FLT_MAX
                     : (v.target >= 0.0f ? v.target : v.scroll) + (v.tops.back() - old_total);
    else if (!appended || (o.follow && v.at_bottom))
      v.target = FLT_MAX;
    v.target_frames = 0;
  } else if (wrap_w != v.wrap_w) {
    v.layout(wrap_w);
    if (v.at_bottom)
      v.target = FLT_MAX;
  }
  const float total = v.tops.back();
  const float view_h = h - 2.0f * st.WindowPadding.y;
  const float max_scroll = ImMax(0.0f, total - view_h);
  if (v.target >= 0.0f)
    ImGui::SetNextWindowScroll(ImVec2(-1.0f, ImMin(v.target, max_scroll)));

  bool wheel_up_at_top = false;
  ImGui::BeginChild(label && *label ? label : "##text_view", ImVec2(fit ? w : 0.0f, h),
                    ImGuiChildFlags_Borders);
  {
    const float scroll = ImGui::GetScrollY();
    const std::size_t n = v.lines.size();
    // The first line in view, then each one down to the bottom of the view.
    std::size_t i = static_cast<std::size_t>(
        std::upper_bound(v.tops.begin(), v.tops.begin() + static_cast<std::ptrdiff_t>(n), scroll) -
        v.tops.begin());
    i = i > 0 ? i - 1 : 0;
    // §5.28 a drag over it selects a part of its text, in place: the lines in view, where each was
    // drawn and the width it wrapped at, kept while its layout may be asked for.
    TextSelection &ts = context_menus().sel;
    TextSelection::Item sel_item = ts.begin_item();
    ImGuiWindow *child = ImGui::GetCurrentWindow();
    struct Shown {
      std::size_t line;
      ImVec2 at;
      float wrap;
    };
    std::vector<Shown> shown;
    if (wrap_w > 0.0f)
      ImGui::PushTextWrapPos(0.0f);
    for (; i < n && v.tops[i] < scroll + view_h; ++i) {
      ImGui::SetCursorPos(ImVec2(st.WindowPadding.x, st.WindowPadding.y + v.tops[i]));
      const auto &ln = v.lines[i];
      if (sel_item.want)
        shown.push_back({i,
                         ImVec2(child->DC.CursorPos.x,
                                child->DC.CursorPos.y + child->DC.CurrLineTextBaseOffset),
                         ImGui::CalcWrapWidthForPos(child->DC.CursorPos, child->DC.TextWrapPos)});
      ImGui::TextUnformatted(v.text.data() + ln.first, v.text.data() + ln.second);
    }
    if (wrap_w > 0.0f)
      ImGui::PopTextWrapPos();
    ImGui::SetCursorPos(ImVec2(st.WindowPadding.x, st.WindowPadding.y + total));
    ImGui::Dummy(ImVec2(0.0f, 0.0f)); // the content's height, so the scroll range is the text's
    ts.end_item(sel_item, child->InnerClipRect, v.text.data(), v.text.size(),
                [&](TextSelection::Layout &L) {
                  for (const Shown &s : shown)
                    L.add_text(v.lines[s.line].first, v.lines[s.line].second, s.at, s.wrap,
                               ImGui::GetFontSize());
                });
    // A drag that leaves the view above or below scrolls it, a line a frame, so the selection goes
    // on into the lines out of view.
    if (ts.dragging && ts.item == sel_item.id && ImGui::GetActiveID() == ts.item) {
      const float my = ImGui::GetIO().MousePos.y;
      if (my < child->InnerClipRect.Min.y)
        ImGui::SetScrollY(ImMax(0.0f, ImGui::GetScrollY() - lh));
      else if (my > child->InnerClipRect.Max.y)
        ImGui::SetScrollY(ImGui::GetScrollY() + lh);
    }
    v.scroll = ImGui::GetScrollY();
    v.at_bottom = v.scroll >= max_scroll - 1.0f;
    // The target is reached (or given up on, so the user's scroll is never fought for long).
    if (v.target >= 0.0f &&
        (std::fabs(v.scroll - ImMin(v.target, max_scroll)) < 1.0f || ++v.target_frames > 8))
      v.target = -1.0f;
    wheel_up_at_top =
        ImGui::IsWindowHovered() && ImGui::GetIO().MouseWheel > 0.0f && v.scroll <= 0.5f;
    // §5.28 its context menu: Copy line (the line under the pointer, a chat message), Copy all and
    // Select text...
    ContextMenus &cm = context_menus();
    const ImGuiID menu = ImGui::GetID("##text_view_menu");
    if (cm.requested(true)) {
      const float y = ImGui::GetMousePos().y - ImGui::GetWindowPos().y + v.scroll -
                      st.WindowPadding.y; // in the text's own px, from its top
      cm.kind = ContextMenus::Kind::TextView;
      cm.copy.clear();
      if (y >= 0.0f && y < total) {
        const std::size_t at = static_cast<std::size_t>(
            std::upper_bound(v.tops.begin(), v.tops.begin() + static_cast<std::ptrdiff_t>(n), y) -
            v.tops.begin());
        if (at > 0) {
          const auto &ln = v.lines[at - 1];
          cm.copy = v.text.substr(ln.first, ln.second - ln.first);
        }
      }
      cm.all = v.text;
      const std::string *part = ts.part_of_last();
      cm.part = part ? *part : std::string();
      cm.open(menu);
    }
    if (cm.begin(menu)) {
      cm.draw();
      cm.end();
    }
  }
  ImGui::EndChild();
  v.end_y = ImGui::GetCursorPosY();
  m_lastTextView = sp;
  m_lastTextViewWindow = host;

  // The top: reached by scrolling (once, until the view leaves it), the wheel turned up there
  // (at most twice a second), or a text that does not fill the view (once per text, an empty one
  // aside: there is room above it for more).
  // Nothing is reported while the view is still being taken somewhere.
  const double now = ImGui::GetTime();
  const bool at_top = v.scroll <= 0.5f;
  if (total <= view_h + 0.5f) {
    if (!v.reported && !v.text.empty()) {
      ev.at_top = true;
      v.reported = true;
    }
  } else if (v.target >= 0.0f) {
    v.armed = !at_top;
  } else if (at_top && v.armed) {
    ev.at_top = true;
    v.armed = false;
  } else if (!at_top) {
    v.armed = true;
  }
  if (wheel_up_at_top && v.target < 0.0f && now - v.fired_at >= 0.5)
    ev.at_top = true;
  if (ev.at_top)
    v.fired_at = now;
#else
  (void)label;
  (void)key;
  (void)text;
  (void)o;
#endif
  return ev;
}

ariadne::ColorEdit ImGuiBackend::color(const char *label, const float rgb[3]) {
  ariadne::ColorEdit e;
  e.rgb[0] = rgb[0];
  e.rgb[1] = rgb[1];
  e.rgb[2] = rgb[2];
#ifdef CVC_ENABLE_IMGUI
  e.drawn = true;
  reserve_label_width(label, in_flow_row());
  // ColorEdit3 edits e.rgb in place and returns true on any change this frame. Commit immediately
  // (like a discrete widget) — the core writes each change, so the picker reads its own value back
  // next frame with no per-widget edit cache (a colour edit is infrequent, not a continuous drag).
  e.changed = ImGui::ColorEdit3(label, e.rgb);
  e.committed = e.changed;
#else
  (void)label;
#endif
  return e;
}

ariadne::ColorEdit ImGuiBackend::color_hex(const char *label, const float rgb[3]) {
  ariadne::ColorEdit e;
  e.rgb[0] = rgb[0];
  e.rgb[1] = rgb[1];
  e.rgb[2] = rgb[2];
#ifdef CVC_ENABLE_IMGUI
  e.drawn = true;
  reserve_label_width(label, in_flow_row());
  // One "#RRGGBB" field beside the swatch (typed in, or the swatch's picker), not R, G and B
  // fields.
  e.changed = ImGui::ColorEdit3(label, e.rgb, ImGuiColorEditFlags_DisplayHex);
  e.committed = e.changed;
#else
  (void)label;
#endif
  return e;
}

void ImGuiBackend::register_widget(cvc::app &app, std::string custom_type, CustomDrawFn draw) {
  if (draw) {
    // Tell the core loader this type is handled (natively, by this backend) so it does not warn at
    // load that the type is unregistered and fall back to a placeholder — has_widget_type() reports
    // it present and the draw routes here via custom_widget(). (e.g. the stream_view peer-video
    // tile.)
    cvc::ariadne::register_known_widget_type(app, custom_type);
    m_customWidgets[std::move(custom_type)] = std::move(draw);
  }
}

void ImGuiBackend::set_image(const std::string &name, const cvc::image &img) {
  PublishedImage &p = m_images[name];
  p.img = img; // copy-on-write; no pixel copy until data() detaches (it won't — we read const)
  p.dirty = true;
}

void ImGuiBackend::drop_image(const std::string &name) {
  const auto it = m_images.find(name);
  if (it == m_images.end())
    return;
#ifdef CVC_ENABLE_IMGUI
  if (it->second.tex != 0)
    glDeleteTextures(1, &it->second.tex);
#endif
  m_images.erase(it);
}

#ifdef CVC_ENABLE_IMGUI
unsigned int ImGuiBackend::image_texture(const char *name, int &W, int &H) {
  const auto it = m_images.find(name ? name : "");
  if (it == m_images.end())
    return 0;
  PublishedImage &p = it->second;
  if (p.img.width() <= 0 || p.img.height() <= 0)
    return 0;
  // Upload as RGBA8. `const` so data() reads the shared buffer without a COW detach.
  const cvc::image rgba =
      (p.img.format() == cvc::image::pixel_format::RGBA)
          ? p.img
          : p.img.converted(cvc::image::pixel_format::RGBA, cvc::image::data_type::u8);
  W = rgba.width();
  H = rgba.height();
  if (p.tex == 0) {
    glGenTextures(1, &p.tex);
    glBindTexture(GL_TEXTURE_2D, p.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST); // crisp grid cells
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    p.dirty = true;
  }
  glBindTexture(GL_TEXTURE_2D, p.tex);
  if (p.dirty) {
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, H, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba.data());
    p.dirty = false;
  }
  return p.tex;
}
#endif

#ifdef CVC_ENABLE_IMGUI
namespace {
// The room draw_image takes for a picture `width` document px wide of shape `aspect` (height /
// width), on a line with `room` px left: no wider than the room (a phone's narrow window),
// smaller, its shape kept.
ImVec2 image_room(float width, float aspect, float room) {
  width = ui_px(width); // a document's px (the image widget's size:, a stream view's)
  if (room > ImGui::GetFontSize() && width > room)
    width = room;
  return ImVec2(width, width * aspect);
}
} // namespace
#endif

bool ImGuiBackend::draw_image(const char *name, float width) {
#ifdef CVC_ENABLE_IMGUI
  int W = 0, H = 0;
  const unsigned int tex = image_texture(name, W, H);
  if (tex == 0)
    return false;
  ImGui::Image(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)),
               image_room(width, static_cast<float>(H) / static_cast<float>(W), line_room()));
  return true;
#else
  (void)name;
  (void)width;
  return false;
#endif
}

double ImGuiBackend::display_scale() const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext() == nullptr)
    return 1.0;
  // draw_image's width is ui_px of the document's, and ImGui's units are DisplayFramebufferScale
  // pixels (2 on a Retina Mac, whose window is in points).
  const float fb = ImGui::GetIO().DisplayFramebufferScale.y;
  return static_cast<double>(ui_px(1.0f)) * (fb > 0.0f ? fb : 1.0f);
#else
  return 1.0;
#endif
}

// §5.11 lazy loading: the room the picture would take at the cursor is within a display's width
// and height of the window's clip rectangle (its view, within its parents'), so one scrolled into
// view has loaded a screen before. A window that skips its items (collapsed, or a child its
// parent clips away) shows none.
bool ImGuiBackend::image_near_view(float width, float aspect) const {
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentWindowRead()->SkipItems)
    return false;
  const ImVec2 at = ImGui::GetCursorScreenPos();
  const ImVec2 room = image_room(width, aspect, line_room());
  const ImVec2 margin = ImGui::GetMainViewport()->Size;
  return ImGui::IsRectVisible(ImVec2(at.x - margin.x, at.y - margin.y),
                              ImVec2(at.x + room.x + margin.x, at.y + room.y + margin.y));
#else
  (void)width;
  (void)aspect;
  return true;
#endif
}

void ImGuiBackend::reserve_image(float width, float aspect) {
#ifdef CVC_ENABLE_IMGUI
  ImGui::Dummy(image_room(width, aspect, line_room()));
#else
  (void)width;
  (void)aspect;
#endif
}

#ifdef CVC_ENABLE_IMGUI
struct ImGuiBackend::BackdropFrame {
  cvc::ariadne::Backdrop bd;
  ImDrawList *dl = nullptr;
  ImDrawListSplitter split;
  ImVec2 start;
  float avail_w = 0.0f, avail_h = 0.0f;
  bool cell_filled = false; // §5.26 the fill is the table cell's own background
  bool flow_cell = false;   // a cell of a row laid out side by side: its fill is its own width
  bool text_pushed = false; // the text colour that reads on the fill, pushed for the content
};
struct ImGuiBackend::ItemGroupFrame {
  std::string id;
  cvc::ariadne::ItemGroupOptions opts;
  ImDrawList *dl = nullptr;
  ImDrawListSplitter split;
  float right = 0.0f; // the right edge of the room it started with
};
#else
struct ImGuiBackend::BackdropFrame {};
struct ImGuiBackend::ItemGroupFrame {};
#endif

bool ImGuiBackend::set_clipboard(cvc::app &app, const std::string &text) {
  return cvc::gl::clipboard::set(app, text);
}

bool ImGuiBackend::clipboard_read_is_async() { return cvc::gl::clipboard::readIsAsync(); }

int ImGuiBackend::clipboard_begin_read() { return cvc::gl::clipboard::beginRead(); }

cvc::gl::clipboard::ReadState ImGuiBackend::clipboard_poll_read(int ticket, std::string &text) {
  return cvc::gl::clipboard::pollRead(ticket, text);
}

bool ImGuiBackend::field_menu_is_browsers() { return cvc::gl::clipboard::fieldMenuIsBrowsers(); }

void ImGuiBackend::field_menu_arm(const cvc::gl::clipboard::Field *field) {
  cvc::gl::clipboard::armField(field);
}

bool ImGuiBackend::field_menu_taken(unsigned id) { return cvc::gl::clipboard::fieldMenuTaken(id); }

bool ImGuiBackend::field_menu_poll(cvc::gl::clipboard::Field &out) {
  return cvc::gl::clipboard::pollField(out);
}

// §10.8 the file dialog: what SDL answers (on its thread, under `m`), and what it needs until then
// (the filters it reads, the program's callback).
struct ImGuiBackend::FileDialog {
  std::mutex m;
  bool answered = false;
  std::vector<std::string> paths;
  std::string error;
  cvc::ariadne::FilePickDone done; // the drawing thread's
  std::string filter_name = "Files", filter_pattern, dir;
#ifdef CVC_IMGUI_FILE_DIALOG
  SDL_DialogFileFilter filter{nullptr, nullptr};
#endif
};

bool ImGuiBackend::pick_files(const cvc::ariadne::FilePickRequest &req,
                              cvc::ariadne::FilePickDone done) {
#ifdef CVC_IMGUI_FILE_DIALOG
  if (SDL_WasInit(SDL_INIT_VIDEO) == 0 || m_fileDialog)
    return false;
  auto d = std::make_shared<FileDialog>();
  d->done = std::move(done);
  for (const std::string &ext : cvc::ariadne::accepted_extensions(req.accept))
    d->filter_pattern += (d->filter_pattern.empty() ? "" : ";") + ext;
  if (!d->filter_pattern.empty())
    d->filter = SDL_DialogFileFilter{d->filter_name.c_str(), d->filter_pattern.c_str()};
  d->dir = req.dir;
  // A folder to start in, so it ends in a separator: SDL takes a location without one for a file
  // (Windows opened the folder's parent, with the folder's name typed in as the file's).
#ifdef _WIN32
  if (!d->dir.empty() && d->dir.back() != '\\' && d->dir.back() != '/')
    d->dir += '\\';
#else
  if (!d->dir.empty() && d->dir.back() != '/')
    d->dir += '/';
#endif
  m_fileDialog = d;
  auto *keep = new std::shared_ptr<FileDialog>(d);
  // With properties, as SDL_ShowOpenFileDialog itself does, for the title it has no argument for.
  // SDL copies the strings; the filter lives in `d` until the answer.
  const SDL_PropertiesID props = SDL_CreateProperties();
  if (!d->filter_pattern.empty()) {
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, &d->filter);
    SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
  }
  SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, SDL_GetKeyboardFocus());
  if (!d->dir.empty())
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, d->dir.c_str());
  SDL_SetBooleanProperty(props, SDL_PROP_FILE_DIALOG_MANY_BOOLEAN, req.multiple);
  if (!req.title.empty()) // else the system's own, in the user's language
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, req.title.c_str());
  SDL_ShowFileDialogWithProperties(
      SDL_FILEDIALOG_OPENFILE,
      [](void *userdata, const char *const *filelist, int) {
        std::unique_ptr<std::shared_ptr<FileDialog>> held(
            static_cast<std::shared_ptr<FileDialog> *>(userdata));
        FileDialog &st = **held;
        std::lock_guard<std::mutex> lock(st.m);
        if (!filelist) {
          const char *why = SDL_GetError();
          st.error = why && *why ? why : "the file dialog failed";
        } else {
          for (const char *const *f = filelist; *f; ++f)
            st.paths.emplace_back(*f);
        }
        st.answered = true;
      },
      keep, props);
  SDL_DestroyProperties(props);
  return true;
#else
  (void)req;
  (void)done;
  return false;
#endif
}

// §5.29 the Save dialog: what SDL answers (on its thread, under `m`), and what it needs until then.
struct ImGuiBackend::SaveDialog {
  std::mutex m;
  bool answered = false;
  std::string path, error;
  cvc::ariadne::SavePathDone done; // the drawing thread's
  std::string filter_name, filter_pattern, location, title;
#ifdef CVC_IMGUI_FILE_DIALOG
  SDL_DialogFileFilter filter{nullptr, nullptr};
#endif
};

bool ImGuiBackend::ask_save_path(const cvc::ariadne::SavePathRequest &req,
                                 cvc::ariadne::SavePathDone done) {
#ifdef CVC_IMGUI_FILE_DIALOG
  if (SDL_WasInit(SDL_INIT_VIDEO) == 0 || m_saveDialog)
    return false;
  auto d = std::make_shared<SaveDialog>();
  d->done = std::move(done);
  const std::string ext = cvc::ariadne::mime_extension(req.mime);
  if (!ext.empty()) {
    const std::string major = req.mime.substr(0, req.mime.find('/'));
    d->filter_name = major == "image" ? "Image" : major == "video" ? "Video" : "File";
    d->filter_name += " (." + ext + ")";
    d->filter_pattern = ext;
    d->filter = SDL_DialogFileFilter{d->filter_name.c_str(), d->filter_pattern.c_str()};
  }
  // In the Downloads folder, the name filled in, as a browser asks; the system's choice of folder
  // when there is none.
  const std::string dir = cvc::ariadne::downloads_dir();
#ifdef _WIN32
  d->location = dir.empty() ? req.name : dir + "\\" + req.name;
#else
  d->location = dir.empty() ? req.name : dir + "/" + req.name;
#endif
  d->title = req.title;
  m_saveDialog = d;
  auto *keep = new std::shared_ptr<SaveDialog>(d);
  const SDL_PropertiesID props = SDL_CreateProperties();
  if (!d->filter_pattern.empty()) {
    SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_FILTERS_POINTER, &d->filter);
    SDL_SetNumberProperty(props, SDL_PROP_FILE_DIALOG_NFILTERS_NUMBER, 1);
  }
  SDL_SetPointerProperty(props, SDL_PROP_FILE_DIALOG_WINDOW_POINTER, SDL_GetKeyboardFocus());
  SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_LOCATION_STRING, d->location.c_str());
  if (!d->title.empty())
    SDL_SetStringProperty(props, SDL_PROP_FILE_DIALOG_TITLE_STRING, d->title.c_str());
  SDL_ShowFileDialogWithProperties(
      SDL_FILEDIALOG_SAVEFILE,
      [](void *userdata, const char *const *filelist, int) {
        std::unique_ptr<std::shared_ptr<SaveDialog>> held(
            static_cast<std::shared_ptr<SaveDialog> *>(userdata));
        SaveDialog &st = **held;
        std::lock_guard<std::mutex> lock(st.m);
        if (!filelist) {
          const char *why = SDL_GetError();
          st.error = why && *why ? why : "the save dialog failed";
        } else if (*filelist) {
          st.path = *filelist; // none: the user cancelled
        }
        st.answered = true;
      },
      keep, props);
  SDL_DestroyProperties(props);
  return true;
#else
  (void)req;
  (void)done;
  return false;
#endif
}

void ImGuiBackend::begin_frame() {
#ifdef CVC_ENABLE_IMGUI
  context_menus().begin_frame(); // §5.28 a long press
  if (m_focusMain) { // SH20 focus_main_view, unless a modal prompt's shade holds the focus
    m_focusMain = false;
    const ImGuiWindow *shade =
        ImGui::GetCurrentContext() ? ImGui::FindWindowByName(kModalShade) : nullptr;
    if (ImGui::GetCurrentContext() != nullptr && !(shade && shade->WasActive))
      ImGui::FocusWindow(nullptr);
  }
#endif
  m_fontScopes.clear(); // ARIADNE_SPEC.md 10.2 the walk balances them; a frame starts with none
  if (m_saveDialog) { // §5.29 the Save dialog's answer, to the core
    const std::shared_ptr<SaveDialog> d = m_saveDialog;
    std::string path, error;
    bool answered = false;
    {
      std::lock_guard<std::mutex> lock(d->m);
      answered = d->answered;
      path = std::move(d->path);
      error = std::move(d->error);
    }
    if (answered) {
      m_saveDialog.reset();
      if (d->done)
        d->done(std::move(path), std::move(error));
    }
  }
  if (!m_fileDialog)
    return;
  const std::shared_ptr<FileDialog> d = m_fileDialog;
  std::vector<std::string> paths;
  std::string error;
  {
    std::lock_guard<std::mutex> lock(d->m);
    if (!d->answered)
      return;
    paths = std::move(d->paths);
    error = std::move(d->error);
  }
  m_fileDialog.reset();
  std::vector<std::shared_ptr<cvc::ariadne::FileSource>> files;
  for (const std::string &p : paths) {
    std::string why;
    if (std::shared_ptr<cvc::ariadne::FileSource> f = cvc::ariadne::local_file_source(p, &why))
      files.push_back(std::move(f));
    else if (error.empty())
      error = why;
  }
  if (d->done) {
    const std::string why = files.empty() ? error : std::string(); // none and no error: cancelled
    d->done(std::move(files), why);
  }
}

void ImGuiBackend::set_fullscreen_handler(std::function<bool(bool)> set, std::function<bool()> is) {
  m_setFullscreen = std::move(set);
  m_isFullscreen = std::move(is);
}
bool ImGuiBackend::set_fullscreen(bool on) { return m_setFullscreen && m_setFullscreen(on); }
bool ImGuiBackend::is_fullscreen() const { return m_isFullscreen && m_isFullscreen(); }

cvc::ariadne::FullscreenView ImGuiBackend::begin_fullscreen_view() {
  cvc::ariadne::FullscreenView v;
#ifdef CVC_ENABLE_IMGUI
  const ImGuiViewport *vp = ImGui::GetMainViewport();
  ImGui::SetNextWindowPos(vp->Pos);
  ImGui::SetNextWindowSize(vp->Size);
  ImGui::SetNextWindowFocus(); // over everything, and the keys are its
  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
  // A picture shown alone, over the look's scrim made opaque on its background (5.2); `default`'s
  // is today's black.
  ImU32 backdrop = IM_COL32(0, 0, 0, 255);
  if (const ariadne::UiLook *look = m_look.get();
      look &&
      (!look->native || look->overridden.test(static_cast<std::size_t>(ariadne::UiRole::scrim)))) {
    ariadne::UiColor bg = look->role(ariadne::UiRole::background);
    bg.a = 255;
    backdrop = ui_color_u32(ariadne::ui_over(look->role(ariadne::UiRole::scrim), bg));
  }
  ImGui::PushStyleColor(ImGuiCol_WindowBg, backdrop);
  ImGui::Begin("##ari_fullscreen", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollWithMouse);
  ImGui::PopStyleColor();
  ImGui::PopStyleVar(2);
  m_inFullscreenView = true;
  const float scale = ui_px(1.0f) > 0.0f ? ui_px(1.0f) : 1.0f;
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  v.shown = true;
  v.w = avail.x / scale;
  v.h = avail.y / scale;
  v.controls_h = ImGui::GetFrameHeightWithSpacing() / scale;
  v.exit = ImGui::IsKeyPressed(ImGuiKey_Escape, false);
#endif
  return v;
}

void ImGuiBackend::end_fullscreen_view() {
#ifdef CVC_ENABLE_IMGUI
  if (m_inFullscreenView)
    ImGui::End();
  m_inFullscreenView = false;
#endif
}

void ImGuiBackend::begin_item_group(const char *id, const cvc::ariadne::ItemGroupOptions &opts) {
#ifdef CVC_ENABLE_IMGUI
  auto f = std::make_shared<ItemGroupFrame>();
  f->id = std::string("##ari_group:") + (id ? id : "");
  f->opts = opts;
  f->dl = ImGui::GetWindowDrawList();
  // The content on channel 1, so the highlight, drawn on channel 0 once the area is known, is
  // under it.
  f->split.Split(f->dl, 2);
  f->split.SetCurrentChannel(f->dl, 1);
  f->right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
  ImGui::BeginGroup();
  m_itemGroups.push_back(std::move(f));
#else
  (void)id;
  (void)opts;
#endif
}

void ImGuiBackend::end_item_group() {
#ifdef CVC_ENABLE_IMGUI
  if (m_itemGroups.empty())
    return;
  std::shared_ptr<ItemGroupFrame> f = std::move(m_itemGroups.back());
  m_itemGroups.pop_back();
  ImGui::EndGroup();
  // As wide as the room it had (a feed's card: the whole row is the post), at least its content.
  const ImVec2 mn = ImGui::GetItemRectMin();
  const ImVec2 mx(std::max(ImGui::GetItemRectMax().x, f->right), ImGui::GetItemRectMax().y);
  // The group's item: a button over all of it, submitted after what it holds, so a button, a
  // checkbox or a field in it (which took the hover first) keeps its own clicks. It takes the
  // place EndGroup gave the group, so the layout after it is the same. A click is a tap: released
  // over it, the pointer not dragged far (a finger scrolling the feed opens nothing). Keyboard
  // navigation reaches it when it is focusable.
  ImGui::SetCursorScreenPos(mn);
  const ImGuiButtonFlags flags =
      f->opts.focusable ? ImGuiButtonFlags_EnableNav : ImGuiButtonFlags_None;
  const bool pressed = ImGui::InvisibleButton(
      f->id.c_str(), ImVec2(std::max(1.0f, mx.x - mn.x), std::max(1.0f, mx.y - mn.y)), flags);
  const float slop = ImGui::GetIO().MouseDragThreshold;
  m_groupHitId = ImGui::GetItemID();
  m_groupHit =
      pressed && (!ImGui::GetIO().MouseReleased[ImGuiMouseButton_Left] ||
                  ImGui::GetIO().MouseDragMaxDistanceSqr[ImGuiMouseButton_Left] <= slop * slop);
  f->split.SetCurrentChannel(f->dl, 0);
  if (f->opts.highlight && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    const ImGuiCol col = ImGui::IsItemActive() ? ImGuiCol_HeaderActive : ImGuiCol_HeaderHovered;
    f->dl->AddRectFilled(mn, mx, ImGui::GetColorU32(col), ImGui::GetStyle().FrameRounding);
  }
  f->split.Merge(f->dl);
#endif
}

void ImGuiBackend::begin_context_area(const char *id, cvc::ariadne::ContextMenuOver over) {
#ifdef CVC_ENABLE_IMGUI
  const bool item = over == cvc::ariadne::ContextMenuOver::Item;
  m_contextAreas.push_back(item);
  context_menus().areas.push_back(ImGui::GetID(id)); // a menu opened inside it takes its items
  if (item)
    ImGui::BeginGroup();
#else
  (void)id;
  (void)over;
#endif
}

void ImGuiBackend::end_context_area() {
#ifdef CVC_ENABLE_IMGUI
  if (m_contextAreas.empty())
    return;
  const bool item = m_contextAreas.back();
  m_contextAreas.pop_back();
  ContextMenus &cm = context_menus();
  if (!cm.areas.empty())
    cm.areas.pop_back();
  if (!item)
    return;
  // The group makes the area one rect for the menu; the item drawn last inside it stays the last
  // item, so the core's on_click, on_hover and tooltip after it still see the widget's own.
  ImGuiContext &g = *ImGui::GetCurrentContext();
  const ImGuiLastItemData inner = g.LastItemData;
  ImGui::EndGroup();
  const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
  m_contextRect[0] = mn.x;
  m_contextRect[1] = mn.y;
  m_contextRect[2] = mx.x;
  m_contextRect[3] = mx.y;
  g.LastItemData = inner;
#endif
}

bool ImGuiBackend::begin_context_menu(const char *id, cvc::ariadne::ContextMenuOver over,
                                      cvc::ariadne::ContextMenuOpen &opened) {
#ifdef CVC_ENABLE_IMGUI
  using cvc::ariadne::ContextMenuOver;
  ContextMenus &cm = context_menus();
  const ImGuiID area = ImGui::GetID(id);
  const ImGuiID popup = ImHashStr("##cvc.area", 0, area);
  const ImGuiIO &io = ImGui::GetIO();
  // Where in the area it opened from: its top left (a window's content's; the screen's).
  ImVec2 origin(0.0f, 0.0f);
  if (over == ContextMenuOver::Item)
    origin = ImVec2(m_contextRect[0], m_contextRect[1]);
  else if (over == ContextMenuOver::Window)
    origin = ImGui::GetCurrentWindow()->InnerRect.Min;
  // This frame's one request to open a menu, when nothing inside the area took it (a text's, a
  // field's own menu): a right-click released where it went down (a right-drag pans a view or
  // turns the main view's camera, so it opens nothing), a touch screen's long press (the menu
  // takes no tap until the finger lifts), or the Menu key or Shift+F10 at the pointer. Over this
  // menu's area, and no window above it (a popup open there included).
  if (!cm.taken()) {
    const float slop2 = io.MouseDragThreshold * io.MouseDragThreshold;
    const bool asked = (io.MouseReleased[ImGuiMouseButton_Right] &&
                        io.MouseDragMaxDistanceSqr[ImGuiMouseButton_Right] <= slop2) ||
                       cm.long_press || ImGui::IsKeyPressed(ImGuiKey_Menu, false) ||
                       (io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_F10, false));
    constexpr ImGuiHoveredFlags kWin =
        ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem;
    bool over_it = false;
    if (asked && over == ContextMenuOver::Item)
      over_it = ImGui::IsWindowHovered(kWin) &&
                ImGui::IsMouseHoveringRect(origin, ImVec2(m_contextRect[2], m_contextRect[3]));
    else if (asked && over == ContextMenuOver::Window)
      over_it = ImGui::IsWindowHovered(kWin);
    else if (asked) // the main view: wherever no window is
      over_it = !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow |
                                        ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
                                        ImGuiHoveredFlags_AllowWhenBlockedByPopup);
    if (over_it) {
      cm.kind = ContextMenus::Kind::Document;
      cm.open(popup);
      cm.area = area;
    }
  }
  // Open over this area: a menu of its own, or one opened on something inside it, whose own items
  // come first and this area's after them, under a separator (the same popup, begun again).
  if (cm.area != area || cm.host == 0 || !cm.begin(cm.host))
    return false;
  if (cm.taken()) {
    opened.now = true;
    opened.via = cm.via;
    if (std::strcmp(cm.via, "key") != 0) {
      opened.x = cm.at.x - origin.x;
      opened.y = cm.at.y - origin.y;
    }
  }
  if (cm.kind != ContextMenus::Kind::Document)
    ImGui::Separator();
  return true;
#else
  (void)id;
  (void)over;
  (void)opened;
  return false;
#endif
}

void ImGuiBackend::end_context_menu() {
#ifdef CVC_ENABLE_IMGUI
  context_menus().end();
#endif
}

void ImGuiBackend::draw_main_window(const cvc::ariadne::MainWindowDraw &mw) {
#ifdef CVC_ENABLE_IMGUI
  namespace ari = cvc::ariadne;
  const ari::MainWindow &look = mw.look;
  if (look.show == ari::MainWindowShow::Scene)
    return; // the main view shows
  const ImGuiIO &io = ImGui::GetIO();
  const float w = io.DisplaySize.x, h = io.DisplaySize.y;
  if (w <= 0.0f || h <= 0.0f)
    return;
  ImDrawList *dl = ImGui::GetBackgroundDrawList();
  const auto rgb = [](const std::array<float, 3> &c) {
    return ImGui::ColorConvertFloat4ToU32(ImVec4(c[0], c[1], c[2], 1.0f));
  };
  if (look.show == ari::MainWindowShow::Gradient) {
    // Each band a convex polygon, a colour at each vertex: a fan of triangles that ImGui shades
    // across, which is the linear blend exactly.
    const ImVec2 white = dl->_Data->TexUvWhitePixel;
    for (const ari::GradientPolygon &g :
         ari::gradient_polygons(ari::gradient_stops(look), look.gradient_angle, w, h)) {
      const int n = static_cast<int>(g.size());
      dl->PrimReserve((n - 2) * 3, n);
      const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
      for (int i = 1; i + 1 < n; ++i) {
        dl->PrimWriteIdx(base);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + i));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(base + i + 1));
      }
      for (const ari::GradientVertex &v : g)
        dl->PrimWriteVtx(ImVec2(v.x, v.y), white, rgb(v.rgb));
    }
    return;
  }
  // The colour, under a picture's margins and its transparent pixels, and alone until it loads;
  // under a canvas (ARIADNE_CANVAS.md 5.1), drawn over all of it.
  dl->AddRectFilled(ImVec2(0.0f, 0.0f), ImVec2(w, h), rgb(look.color));
  if (look.show == ari::MainWindowShow::Canvas) {
    if (mw.canvas)
      draw_main_canvas(*mw.canvas);
    return;
  }
  if (look.show == ari::MainWindowShow::Color || mw.image.empty())
    return;
  int W = 0, H = 0;
  const unsigned int tex = image_texture(mw.image.c_str(), W, H);
  if (tex == 0)
    return;
  // Scaled to the display, so smoothed both ways (a published picture is nearest when enlarged).
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  // tile and center are at one picture pixel per display pixel: the display's own scale.
  const float sx = io.DisplayFramebufferScale.x > 0.0f ? io.DisplayFramebufferScale.x : 1.0f;
  const float sy = io.DisplayFramebufferScale.y > 0.0f ? io.DisplayFramebufferScale.y : 1.0f;
  const ari::MainWindowFit fit =
      look.show == ari::MainWindowShow::Video ? look.video_fit : look.image_fit;
  const ImTextureID id = static_cast<ImTextureID>(static_cast<std::intptr_t>(tex));
  for (const ari::ImageQuad &q : ari::image_quads(fit, w, h, W / sx, H / sy))
    dl->AddImage(id, ImVec2(q.x0, q.y0), ImVec2(q.x1, q.y1), ImVec2(q.u0, q.v0),
                 ImVec2(q.u1, q.v1));
#else
  (void)mw;
#endif
}

// ARIADNE_SHELL.md 4.14 the main view's frame rate. On the background draw list, so under every
// window and the menu bar, and in no window, so it takes no input (a click there reaches the main
// view). At the top right of the work area (below the main menu bar), on a plate of the window
// colour so it reads over any scene, in the monospace font's regular face (ImGuiOverlay::monoFont)
// at the UI's size; where the context has none (a host's own context that loadUiFonts did not
// fill), in the current font, each character centred in a cell as wide as its widest digit, so the
// digits stay put there too.
void ImGuiBackend::draw_frame_rate(const std::string &text) {
#ifdef CVC_ENABLE_IMGUI
  ImGuiIO &io = ImGui::GetIO();
  if (text.empty() || io.DisplaySize.x <= 0.0f || io.DisplaySize.y <= 0.0f)
    return;
  ImFont *mono = ImGuiOverlay::monoFont(io, 0);
  ImFont *font = mono ? mono : ImGui::GetFont();
  const float size = ImGui::GetFontSize();
  const auto advance = [&](char c) {
    const char one[2] = {c, '\0'};
    return font->CalcTextSizeA(size, FLT_MAX, 0.0f, one).x;
  };
  float cell = 0.0f;
  for (char c = '0'; c <= '9'; ++c)
    cell = std::max(cell, advance(c));
  const ImGuiStyle &style = ImGui::GetStyle();
  const ImGuiViewport *vp = ImGui::GetMainViewport();
  const ImVec2 pad = style.FramePadding;
  const float margin = std::floor(style.ItemSpacing.x);
  const float right = std::floor(vp->WorkPos.x + vp->WorkSize.x - margin);
  const float top = std::floor(vp->WorkPos.y + margin);
  const ImVec2 p0(std::floor(right - cell * static_cast<float>(text.size()) - 2.0f * pad.x), top);
  const ImVec2 p1(right, std::floor(top + size + 2.0f * pad.y));
  ImDrawList *dl = ImGui::GetBackgroundDrawList();
  dl->AddRectFilled(p0, p1, ImGui::GetColorU32(ImGuiCol_WindowBg, 0.7f), style.FrameRounding);
  const ImU32 ink = ImGui::GetColorU32(ImGuiCol_Text);
  float x = p0.x + pad.x;
  for (char c : text) {
    if (c != ' ') {
      const char one[2] = {c, '\0'};
      dl->AddText(font, size, ImVec2(std::floor(x + 0.5f * (cell - advance(c))), p0.y + pad.y), ink,
                  one);
    }
    x += cell;
  }
#else
  (void)text;
#endif
}

bool ImGuiBackend::begin_section(const char *title, const char *id) {
#ifdef CVC_ENABLE_IMGUI
  const std::string label = std::string(title ? title : "") + "##" + (id ? id : "");
  return ImGui::CollapsingHeader(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
#else
  return Backend::begin_section(title, id);
#endif
}

void ImGuiBackend::begin_backdrop(const cvc::ariadne::Backdrop &bd) {
#ifdef CVC_ENABLE_IMGUI
  auto f = std::make_shared<BackdropFrame>();
  f->bd = bd;
  f->dl = ImGui::GetWindowDrawList();
  f->start = ImGui::GetCursorScreenPos();
  const ImVec2 avail = ImGui::GetContentRegionAvail();
  f->avail_w = avail.x;
  f->avail_h = avail.y;
  // §5.26 a fill in a table's cell is the cell's background, the whole cell.
  if (bd.has_fill && bd.cell && !m_grids.empty() && !m_grids.back().split && !m_grids.back().flow) {
    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                           ImGui::GetColorU32(ImVec4(bd.fill[0], bd.fill[1], bd.fill[2],
                                                     std::clamp(bd.opacity, 0.0f, 1.0f))));
    f->cell_filled = true;
  }
  f->flow_cell = bd.cell && in_flow_row();
  // On a fill alone, the content's text is black or white, whichever reads on it (dimmed toward
  // the dark window by opacity), as in a terminal; a text the document coloured keeps its colour.
  if (bd.has_fill && bd.image.empty()) {
    const float k = std::clamp(bd.opacity, 0.0f, 1.0f);
    const float lum = k * (0.299f * bd.fill[0] + 0.587f * bd.fill[1] + 0.114f * bd.fill[2]);
    ImGui::PushStyleColor(ImGuiCol_Text, lum > 0.55f ? ImVec4(0.0f, 0.0f, 0.0f, 1.0f)
                                                     : ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
    f->text_pushed = true;
  }
  // The content on channel 1, so the picture, drawn last on channel 0, ends up under it.
  f->split.Split(f->dl, 2);
  f->split.SetCurrentChannel(f->dl, 1);
  ImGui::BeginGroup();
  m_backdrops.push_back(std::move(f));
#else
  (void)bd;
#endif
}

void ImGuiBackend::end_backdrop() {
#ifdef CVC_ENABLE_IMGUI
  if (m_backdrops.empty())
    return;
  std::shared_ptr<BackdropFrame> f = std::move(m_backdrops.back());
  m_backdrops.pop_back();
  if (f->text_pushed)
    ImGui::PopStyleColor();
  const cvc::ariadne::Backdrop &bd = f->bd;
  // A group's area: at least its authored size (px at the UI's size, or percent of the space it
  // started in), and the full width available where it set none, as a banner is.
  const auto extent = [](const cvc::ariadne::Extent &e, float avail) {
    if (e.unit == cvc::ariadne::Unit::Px)
      return ui_px(e.value);
    if (e.unit == cvc::ariadne::Unit::Percent)
      return avail * e.value / 100.0f;
    return 0.0f;
  };
  const float want_w = bd.size.w.is_set() ? extent(bd.size.w, f->avail_w) : f->avail_w;
  const float want_h = extent(bd.size.h, f->avail_h);
  const ImVec2 now = ImGui::GetCursorScreenPos();
  if (!bd.window && want_h > now.y - f->start.y)
    ImGui::Dummy(ImVec2(0.0f, want_h - (now.y - f->start.y)));
  ImGui::EndGroup();
  ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
  if (bd.window) {
    const ImRect inner = ImGui::GetCurrentWindow()->InnerRect;
    mn = inner.Min;
    mx = inner.Max;
  } else if (!f->flow_cell) {
    mx.x = std::max(mx.x, mn.x + want_w);
  }
  f->split.SetCurrentChannel(f->dl, 0);
  // §5.26 the fill, under the picture.
  if (bd.has_fill && !f->cell_filled && mx.x > mn.x && mx.y > mn.y)
    f->dl->AddRectFilled(mn, mx,
                         ImGui::GetColorU32(ImVec4(bd.fill[0], bd.fill[1], bd.fill[2],
                                                   std::clamp(bd.opacity, 0.0f, 1.0f))));
  int W = 0, H = 0;
  const unsigned int tex = bd.image.empty() ? 0 : image_texture(bd.image.c_str(), W, H);
  if (tex != 0 && mx.x > mn.x && mx.y > mn.y) {
    const float rw = mx.x - mn.x, rh = mx.y - mn.y;
    ImVec2 p0 = mn, p1 = mx, uv0(0.0f, 0.0f), uv1(1.0f, 1.0f);
    if (bd.fit == cvc::ariadne::ImageFit::Cover) { // the middle of the picture, the area filled
      const float k = std::max(rw / W, rh / H);
      const float u = std::min(1.0f, rw / (W * k)), v = std::min(1.0f, rh / (H * k));
      uv0 = ImVec2((1.0f - u) * 0.5f, (1.0f - v) * 0.5f);
      uv1 = ImVec2(uv0.x + u, uv0.y + v);
    } else if (bd.fit == cvc::ariadne::ImageFit::Contain) { // all of the picture, centred
      const float k = std::min(rw / W, rh / H);
      const ImVec2 size(W * k, H * k);
      p0 = ImVec2(mn.x + (rw - size.x) * 0.5f, mn.y + (rh - size.y) * 0.5f);
      p1 = ImVec2(p0.x + size.x, p0.y + size.y);
    }
    const int alpha = std::clamp(static_cast<int>(bd.opacity * 255.0f + 0.5f), 0, 255);
    f->dl->PushClipRect(mn, mx, true);
    f->dl->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)), p0, p1, uv0, uv1,
                    IM_COL32(255, 255, 255, alpha));
    f->dl->PopClipRect();
  }
  f->split.Merge(f->dl);
#endif
}

bool ImGuiBackend::draw_image_fit(const char *name, float box_w, float box_h) {
#ifdef CVC_ENABLE_IMGUI
  int W = 0, H = 0;
  const unsigned int tex = image_texture(name, W, H);
  if (tex == 0 || !(box_w > 0.0f) || !(box_h > 0.0f))
    return false;
  box_w = ui_px(box_w);
  box_h = ui_px(box_h);
  // A box wider than the line's room (a phone's narrow window) shrinks to it, its shape kept.
  const float room = line_room();
  if (room > ImGui::GetFontSize() && box_w > room) {
    box_h *= room / box_w;
    box_w = room;
  }
  const float s = std::min(box_w / static_cast<float>(W), box_h / static_cast<float>(H));
  const ImVec2 size(static_cast<float>(W) * s, static_cast<float>(H) * s);
  // The box (black bars where the picture leaves it), the picture centred in it, then the box's
  // space in the layout.
  const ImVec2 p0 = ImGui::GetCursorScreenPos();
  const ImVec2 at(p0.x + 0.5f * (box_w - size.x), p0.y + 0.5f * (box_h - size.y));
  ImDrawList *dl = ImGui::GetWindowDrawList();
  dl->AddRectFilled(p0, ImVec2(p0.x + box_w, p0.y + box_h), IM_COL32(0, 0, 0, 255));
  dl->AddImage(static_cast<ImTextureID>(static_cast<std::intptr_t>(tex)), at,
               ImVec2(at.x + size.x, at.y + size.y));
  ImGui::Dummy(ImVec2(box_w, box_h));
  return true;
#else
  (void)name;
  (void)box_w;
  (void)box_h;
  return false;
#endif
}

ariadne::CustomEdit ImGuiBackend::custom_widget(const char *type, const std::string &current,
                                                const cvc::ariadne::Widget &w) {
  // Dispatch to the host's registered raw-ImGui draw fn; unknown type -> not handled,
  // so the core draws a placeholder. The draw fn (in the host TU) does the ImGui work.
  const auto it = m_customWidgets.find(type ? type : "");
  if (it == m_customWidgets.end() || !it->second)
    return {}; // handled == false
  cvc::ariadne::CustomEdit e = it->second(current, w);
  e.handled = true; // it was drawn by a registered handler, regardless of edit state
  return e;
}

void ImGuiBackend::install(cvc::ariadne::Runtime &rt, ImGuiOverlay &overlay) {
  cvc::ariadne::Runtime *r = &rt;
  overlay.setDrawCallback([r] { r->render(); });
  m_overlay = &overlay;
}

#ifdef CVC_ENABLE_IMGUI
struct ImGuiBackend::HostStyle {
  ImGuiStyle style;
};
#else
struct ImGuiBackend::HostStyle {};
#endif

// docs/roadmap/ARIADNE_THEMES.md 5.2. The runtime calls it once a change, before the frame.
void ImGuiBackend::apply_ui_look(const cvc::ariadne::UiLook &look) {
  m_look = std::make_shared<const cvc::ariadne::UiLook>(look);
#ifdef CVC_ENABLE_IMGUI
  if (m_overlay) {
    // The overlay's own style, built on the one it captured: its next frame derives the live
    // style from it, colours and scaled sizes together. Nothing here touches the current context,
    // which may be another app's overlay's.
    if (const ImGuiStyle *host = m_overlay->hostStyle())
      m_overlay->setBaseStyle(imgui_style_for_look(look, *host));
  } else if (ImGui::GetCurrentContext() != nullptr) {
    // No overlay (setImGuiContext): the context's style as the host left it, taken at the first
    // look. The host's scale is its own business: the style is the look's at that size.
    if (!m_hostStyle)
      m_hostStyle = std::make_shared<HostStyle>(HostStyle{ImGui::GetStyle()});
    ImGui::GetStyle() = imgui_style_for_look(look, m_hostStyle->style);
  }
#endif
  // The UI's size (Q1): a `scale` leaf sets it; when the leaf goes, the host's own size again.
  if (m_overlay) {
    if (look.scale_chosen) {
      if (m_hostUiScale < 0.0f)
        m_hostUiScale = m_overlay->uiScale();
      if (m_overlay->uiScale() != look.scale)
        m_overlay->setUiScale(look.scale);
    } else if (m_hostUiScale >= 0.0f) {
      m_overlay->setUiScale(m_hostUiScale);
      m_hostUiScale = -1.0f;
    }
  }
  if (m_lookHandler)
    m_lookHandler(look);
}

cvc::ariadne::UiLookSupport ImGuiBackend::ui_look_support() const {
  cvc::ariadne::UiLookSupport s;
#ifdef CVC_ENABLE_IMGUI
  s.colors = cvc::ariadne::UiLookSupport::Colors::all;
  s.metrics = cvc::ariadne::UiLookSupport::Metrics::all;
#endif
  s.system_mode = m_tellsSystemMode;
  return s;
}

void ImGuiBackend::setImGuiContext(ImGuiContext *ctx) {
#ifdef CVC_ENABLE_IMGUI
  ImGui::SetCurrentContext(ctx);
#else
  (void)ctx;
#endif
}

std::string ImGuiBackend::focused_window() {
#ifdef CVC_ENABLE_IMGUI
  const ImGuiContext *g = ImGui::GetCurrentContext();
  if (g == nullptr || g->NavWindow == nullptr)
    return std::string();
  const ImGuiWindow *w = g->NavWindow->RootWindow ? g->NavWindow->RootWindow : g->NavWindow;
  return w->Name ? w->Name : "";
#else
  return std::string();
#endif
}

void ImGuiBackend::display_size(float &w, float &h) {
  w = h = 0.0f;
#ifdef CVC_ENABLE_IMGUI
  if (ImGui::GetCurrentContext() == nullptr)
    return;
  w = ImGui::GetIO().DisplaySize.x;
  h = ImGui::GetIO().DisplaySize.y;
#endif
}

} // namespace gl
} // namespace cvc

#ifndef CVC_GL_CLIPBOARD_H
#define CVC_GL_CLIPBOARD_H

#include <string>

namespace cvc {
class app;
namespace gl {

// -----------
// Clipboard
// -----------
// System clipboard access for cvcGL apps — and the copy/paste ImGui uses.
//
//     cvc::gl::clipboard::set(app, "hello");     // copy
//     std::string s = cvc::gl::clipboard::get(app);
//
// ImGuiOverlay installs these into ImGui automatically, so Ctrl+C / Ctrl+V in an
// InputText Just Work wherever the platform allows it. There is no ImGui
// platform backend under us (the window is cvcGL's, SDL's or VTK's), so this
// is the layer that fills that gap.
//
// PLATFORM REALITY — this is not uniform, and pretending otherwise would be a
// lie:
//   * Under cvcGL's SDL3 window (the onscreen window on Windows, Linux and
//     macOS when cvcGL has SDL3): SDL's clipboard, Wayland included. The
//     platform notes below are for VTK's own window ($CVCGL_SDL_WINDOW=0, or a
//     cvcGL without SDL3) and the browser.
//   * Windows: Dear ImGui's core already ships a complete Win32 implementation
//     (OpenClipboard/CF_UNICODETEXT), so we leave ImGui's default in place and
//     these functions forward to it. Nothing to do, nothing to maintain.
//   * X11/Linux: implemented here (an X11 selection owner + a request round
//     trip). Note the X11 rule that a selection belongs to a live client: text
//     copied from a cvcGL app disappears when the app exits, unless a clipboard
//     manager takes ownership. That is X11, not a bug here.
//   * macOS: NSPasteboard, when built with the Cocoa bits.
//   * WebAssembly: COPY works (navigator.clipboard.writeText). PASTE cannot be
//     synchronous — ImGui's getter must return immediately, while the browser's
//     readText() is async, secure-context-only and permission/gesture gated
//     (Firefox and Safari prompt on EVERY read). So get() returns the most
//     recent text the PAGE saw via a real paste event (Ctrl+V / long-press
//     Paste), which the browser delivers synchronously to a listener. A paste
//     the app never received returns empty rather than blocking or lying.
//
// available() tells you which half you actually have, so a UI can grey out a
// Paste button instead of silently doing nothing.
namespace clipboard {

// Copy `text` to the system clipboard. Returns false when the platform refused
// (e.g. a browser without transient activation). `app` holds what the platform
// needs for it: on X11 the app's own X connection, which owns the selection
// until another client copies or the app is destroyed.
bool set(cvc::app &app, const std::string &text);

// The clipboard's current text, or "" when unavailable (see the wasm note).
std::string get(cvc::app &app);

// What this build/platform can actually do.
bool canCopy();
bool canPaste();

// In a browser, installs the page's side now: the paste listener get() reads, and what lets
// Ctrl+V reach it. The first call to any function here installs it as well, but a paste before
// that came and went unseen, so ImGuiOverlay calls this when it is made. Natively it does nothing.
void install();

// A Copy or Paste chosen from a context menu (docs/ARIADNE.md §5.28), in a browser. Natively
// get() and set() answer at once, so a menu calls them and none of this is needed: readIsAsync()
// is false there, and the rest do nothing.
//
// In a browser a menu's Paste cannot use get(): no paste event came with it. It asks
// navigator.clipboard.readText() instead, which answers later. Chrome asks the user once for the
// permission; Firefox and Safari show their own Paste button each time, and Safari answers only
// within the click itself. ImGui sees a click a frame after the browser does, so arm() says what
// the item under the pointer is (a Copy and the text it copies, or a Paste), and a page listener
// makes the call inside the pointer release over it. beginRead() then takes the read that release
// started, or starts one (still within the click's user activation, which is enough for Chrome
// and Firefox), and pollRead() says when it answered. set() skips a text the release has just
// written.
enum class ReadState { Pending, Done, Failed };
bool readIsAsync();
// `copy`: the text a Copy under the pointer copies (null: none); `paste`: a Paste is under it.
// Call it when the item under the pointer changes, and with (nullptr, false) when there is none.
void arm(const std::string *copy, bool paste);
// A read's ticket, for pollRead (0 natively).
int beginRead();
// Pending until the browser answers; then Done with `text` filled, or Failed (the permission or
// the prompt refused, no clipboard API, an insecure page). The ticket is spent once it answers.
ReadState pollRead(int ticket, std::string &text);

// A field's context menu in a browser is the browser's own (docs/ARIADNE.md §5.28), so that its
// Paste is the browser's paste, which asks nothing, where a page's read makes Firefox and Safari
// show a Paste button of their own as well. A right press of the mouse over a field puts a
// transparent editor of the page's under the pointer (a textarea; a password input for a masked
// field), holding the field's text and selection, and the browser opens its menu over that.
// What the menu does there (Cut, Paste, Select all, anything else that changes the editor) comes
// back as the editor's whole text and selection, which the field takes; Copy copies from the
// editor. The editor goes on the next press or a key that is not its own (Ctrl or Cmd with C, X,
// V or A), and the keys go to the page's canvas again.
//
// The field under the pointer, as the page is told of it: its ImGui id, its text and selection
// [a, b) in bytes (a == b: the cursor), whether it is a password's, whether it keeps line breaks
// (a paste into a one-line field drops them), and where it is ([x0, y0, x1, y1] on a screen
// `view` wide and high, the units of `rect`, which the page scales to its canvas).
struct Field {
  unsigned id = 0;
  std::string text;
  int a = 0, b = 0;
  bool masked = false;
  bool multiline = false;
  float rect[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  float view[2] = {0.0f, 0.0f};
};
// Whether a field's menu is the browser's: true in a browser, false natively, where the rest of
// these do nothing.
bool fieldMenuIsBrowsers();
// The field under the pointer this frame (null: none). Call it when that changes.
void armField(const Field *field);
// Whether the last right press put the page's editor over field ID: then its menu is the
// browser's, and no other opens.
bool fieldMenuTaken(unsigned id);
// The editor's latest change, once: `out`'s id, text and selection [a, b). False: none since the
// last call.
bool pollField(Field &out);

} // namespace clipboard
} // namespace gl
} // namespace cvc

#endif // CVC_GL_CLIPBOARD_H

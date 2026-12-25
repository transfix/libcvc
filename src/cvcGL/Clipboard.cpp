// Clipboard — system copy/paste for cvcGL (see the header for the platform
// caveats, which are real and not uniform).
//
// There is no ImGui platform backend under us (the window is cvcGL's), so nothing
// supplies clipboard callbacks by default except on Windows, where Dear ImGui's
// core already ships a complete Win32 implementation. This file fills the gap
// everywhere else: SDL's clipboard under cvcGL's SDL window, and the platform's
// own under VTK's window.

#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/gl/Clipboard.h>
#include <string>
#if defined(CVC_ENABLE_SDL) && !defined(__EMSCRIPTEN__)
#include <SDL3/SDL.h>
#endif

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>

// The EM_JS bodies are JavaScript, which clang-format would mangle (it splits `===`).
// clang-format off

// COPY: navigator.clipboard.writeText is async and gated on transient
// activation (Firefox/Safari want a gesture every time; Chromium remembers the
// permission). We fire and forget — the write happens, we just cannot report
// per-call success synchronously. document.execCommand('copy') is the fallback
// for older/permission-less contexts.
EM_JS(void, cvcgl_clip_write, (const char *text), {
  var s = UTF8ToString(text);
  var C = window.__cvcglClip;
  if (C && C.copied && C.copied.text === s && Date.now() - C.copied.t < 3000) {
    C.copied = null; // the pointer release that picked this Copy has written it (arm)
    return;
  }
  try {
    if (navigator.clipboard && navigator.clipboard.writeText) {
      navigator.clipboard.writeText(s).catch(function() { cvcglClipFallback(s); });
      return;
    }
  } catch (e) {
  }
  cvcglClipFallback(s);
});

// PASTE: ImGui's getter is SYNCHRONOUS; navigator.clipboard.readText() is not,
// and in Firefox/Safari it prompts on every read. So instead of lying or
// blocking, we cache what the PAGE receives from a real paste event (Ctrl+V,
// long-press → Paste), which the browser delivers synchronously to a listener.
// A paste the app never received reads back as empty.
EM_JS(void, cvcgl_clip_install, (), {
  if (window.cvcglClipFallback)
    return;
  window.__cvcglClipText = '';
  window.cvcglClipFallback = function(s) {
    // Legacy path: a throwaway textarea + execCommand('copy').
    var ta = document.createElement('textarea');
    ta.value = s;
    ta.setAttribute('readonly', '');
    ta.style.position = 'fixed';
    ta.style.opacity = '0';
    document.body.appendChild(ta);
    ta.select();
    try {
      document.execCommand('copy');
    } catch (e) {
    }
    document.body.removeChild(ta);
  };
  // A real paste event is the one moment the browser hands us clipboard text
  // synchronously and without a permission prompt.
  document.addEventListener(
      'paste', function(e) {
        try {
          window.__cvcglClipText = (e.clipboardData || window.clipboardData).getData('text');
        } catch (err) {
        }
      });
  // SDL cancels every keydown with Ctrl in it (SDL3's Emscripten_HandleKey counts a Ctrl chord as
  // a navigation key), and a cancelled Ctrl+V pastes nothing: the browser fires no paste event, so
  // the text above never came. This sees Ctrl+V (and Cmd+V) before SDL does, and makes its cancel
  // a no-op for that one event. SDL still hands the key to ImGui, whose paste reads the text.
  window.addEventListener(
      'keydown', function(e) {
        if ((e.ctrlKey || e.metaKey) && !e.altKey && e.code === 'KeyV')
          e.preventDefault = function() {};
      }, true);
  // A context menu's Copy and Paste (arm): the item under the pointer, and the clipboard call
  // made inside the pointer release over it. A mouse's press must have been over the same item
  // too, as a click's is; a finger's has no hover before it lands, so its release is enough.
  var C = window.__cvcglClip = {arm: null, downArm: null, copied: null, gesture: null, reads: {},
                                next: 1};
  C.read = function() {
    var h = {state: 0, text: ''};
    try {
      navigator.clipboard.readText().then(function(t) {
        h.text = t;
        h.state = 1;
      }, function() { h.state = 2; });
    } catch (e) {
      h.state = 2; // no clipboard API (an insecure page, an old browser)
    }
    return h;
  };
  window.addEventListener('pointerdown', function(e) {
    C.downArm = e.button === 0 ? C.arm : null;
  }, true);
  window.addEventListener(
      'pointerup', function(e) {
        var a = C.arm;
        if (!a || e.button !== 0 || (a !== C.downArm && e.pointerType === 'mouse'))
          return;
        if (a.copy !== null) {
          C.copied = {text: a.copy, t: Date.now()};
          try {
            navigator.clipboard.writeText(a.copy).catch(function() { C.copied = null; });
          } catch (err) {
            C.copied = null; // set() tries again, with its fallback
          }
        }
        if (a.paste)
          C.gesture = {h: C.read(), t: Date.now()};
      }, true);

  // A field's menu is the browser's (clipboard.h, Field). C.field: the field under the pointer
  // (armField), its selection in UTF-16 units as the editor counts; C.taken: the field the last
  // right press put the editor over; C.ed: the editor up; C.change: its last change, for pollField.
  C.field = null;
  C.taken = 0;
  C.ed = null;
  C.change = null;
  // The UTF-16 index of byte BYTES of S's UTF-8 (a field counts its selection in bytes).
  C.index = function(s, bytes) {
    var i = 0, n = 0;
    while (i < s.length && n < bytes) {
      var c = s.codePointAt(i);
      n += c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
      i += c >= 0x10000 ? 2 : 1;
    }
    return i;
  };
  C.report = function(ed) {
    var v = ed.el.value, s = ed.el.selectionStart, e = ed.el.selectionEnd;
    C.change = {id: ed.id, text: v, a: lengthBytesUTF8(v.slice(0, s)),
                b: lengthBytesUTF8(v.slice(0, e))};
  };
  // The editor goes. REFOCUS: give the focus back to what had it (the canvas) if the editor had it.
  C.close = function(refocus) {
    var ed = C.ed;
    if (!ed)
      return;
    C.ed = null;
    clearTimeout(ed.timer);
    var had = document.activeElement === ed.el;
    if (ed.el.parentNode)
      ed.el.parentNode.removeChild(ed.el);
    if (refocus && had && ed.before && ed.before.focus)
      ed.before.focus({preventScroll: true});
  };
  // After what the menu did: the editor goes once the browser is done with the event.
  C.done = function(ed) {
    setTimeout(function() {
      if (C.ed === ed)
        C.close(true);
    }, 0);
  };
  // A right press of the mouse over field F at (x, y): the editor goes under the pointer, with the
  // field's text and selection, for the contextmenu event that follows (on the press, or on the
  // release on Windows) to find there.
  C.open = function(f, x, y) {
    var el = document.createElement(f.masked ? 'input' : 'textarea');
    if (f.masked)
      el.type = 'password';
    el.value = f.text;
    el.spellcheck = false; // no misspelling for the menu to select
    el.tabIndex = -1;
    el.setAttribute('autocomplete', 'off');
    el.setAttribute('autocorrect', 'off');
    el.setAttribute('autocapitalize', 'off');
    el.setAttribute('aria-hidden', 'true');
    el.style.cssText = 'position:fixed;left:' + (x - 12) + 'px;top:' + (y - 12) + 'px;' +
                       'width:24px;height:24px;margin:0;padding:0;border:0;outline:none;' +
                       'resize:none;overflow:hidden;opacity:0;background:transparent;' +
                       'color:transparent;caret-color:transparent;z-index:2147483647;';
    var ed = {el: el, id: f.id, a: f.a, b: f.b, multiline: f.multiline, menu: false, timer: 0,
              before: document.activeElement};
    C.ed = ed;
    C.taken = f.id;
    // The menu acts on the editor's selection: put the field's back, after what the press did to
    // it (a caret where it landed; on a Mac, the word under it).
    var select = function() {
      el.focus({preventScroll: true});
      el.setSelectionRange(ed.a, ed.b);
    };
    el.addEventListener('contextmenu', function() {
      ed.menu = true;
      clearTimeout(ed.timer);
      select();
      // Once the browser has read where the menu is (it does so as it opens it), presses and
      // moves go to the canvas again: the editor only keeps the focus, for the menu's items.
      setTimeout(function() { el.style.pointerEvents = 'none'; }, 0);
    });
    // Its Paste: the text in place of the selection, as the field's own paste puts it (a one-line
    // field drops line breaks).
    el.addEventListener('paste', function(e) {
      e.preventDefault();
      var d = e.clipboardData || window.clipboardData;
      var t = d ? d.getData('text/plain') || d.getData('text') || '' : '';
      // No regular expression: EM_JS makes the body a C string, where a backslash outside a quote
      // would become the character itself.
      t = t.split('\r').join('');
      if (!ed.multiline)
        t = t.split('\n').join('');
      el.setRangeText(t, el.selectionStart, el.selectionEnd, 'end');
      C.report(ed);
      C.done(ed);
    });
    // Cut, Delete, an undo, a dictionary's replacement: whatever changed it, the field takes.
    el.addEventListener('input', function() {
      C.report(ed);
      C.done(ed);
    });
    el.addEventListener('copy', function() { C.done(ed); });
    // Select all. Not before the menu (what the press did, which its contextmenu undoes), nor for
    // the selection put back (setSelectionRange fires it too).
    el.addEventListener('select', function() {
      if (!ed.menu || (el.selectionStart === ed.a && el.selectionEnd === ed.b))
        return;
      C.report(ed);
      C.done(ed);
    });
    document.body.appendChild(el);
    select();
  };
  // A press anywhere ends an editor up; a right press of the mouse over the field under the
  // pointer puts one there.
  window.addEventListener('pointerdown', function(e) {
    if (C.ed && e.target !== C.ed.el)
      C.close(false); // the press focuses what it is on
    C.taken = 0;
    var f = C.field;
    if (!f || e.button !== 2 || e.pointerType !== 'mouse')
      return;
    var cv = Module['canvas'];
    if (cv && f.view[0] > 0 && f.view[1] > 0) { // still over the field
      var r = cv.getBoundingClientRect();
      var x = (e.clientX - r.left) * f.view[0] / r.width;
      var y = (e.clientY - r.top) * f.view[1] / r.height;
      if (x < f.rect[0] || y < f.rect[1] || x >= f.rect[2] || y >= f.rect[3])
        return;
    }
    C.open(f, e.clientX, e.clientY);
  }, true);
  // A release with no contextmenu after it (a drag off the field, a page that keeps the menu
  // off): the editor goes.
  window.addEventListener('pointerup', function(e) {
    var ed = C.ed;
    if (!ed || ed.menu || e.button !== 2)
      return;
    ed.timer = setTimeout(function() {
      if (C.ed === ed && !ed.menu)
        C.close(true);
    }, 500);
  }, true);
  // Keys while the editor has the focus (the menu closed without an item, say): Ctrl or Cmd with
  // C, X, V or A are the editor's (its own copy, cut, paste and select all), and SDL does not see
  // them; any other key ends it and goes on to SDL, the canvas having the focus again. Modifiers
  // alone go on to SDL and leave it up.
  window.addEventListener('keydown', function(e) {
    var ed = C.ed;
    if (!ed || e.target !== ed.el)
      return;
    if ((e.ctrlKey || e.metaKey) && !e.altKey && /^Key[CXVA]$/.test(e.code)) {
      e.stopPropagation();
      return;
    }
    if (/^(Control|Meta|Shift|Alt)/.test(e.code) || e.key === 'Control' || e.key === 'Meta' ||
        e.key === 'Shift' || e.key === 'Alt')
      return;
    C.close(true);
  }, true);
});

EM_JS(void, cvcgl_clip_arm_field, (unsigned id, const char *text, int a, int b, int masked,
                                    int multiline, float x0, float y0, float x1, float y1,
                                    float w, float h), {
  var C = window.__cvcglClip;
  if (!id) {
    C.field = null;
    return;
  }
  var s = UTF8ToString(text);
  C.field = {id: id, text: s, a: C.index(s, a), b: C.index(s, b), masked: !!masked,
             multiline: !!multiline, rect: [x0, y0, x1, y1], view: [w, h]};
});

EM_JS(int, cvcgl_clip_field_taken, (unsigned id), {
  return window.__cvcglClip.taken === id ? 1 : 0;
});

// The editor's last change: its field's id (0: none), its text (returned through TEXT, which the
// caller frees) and selection through A and B.
EM_JS(unsigned, cvcgl_clip_poll_field, (char **text, int *a, int *b), {
  var C = window.__cvcglClip;
  var c = C.change;
  if (!c)
    return 0;
  C.change = null;
  var n = lengthBytesUTF8(c.text) + 1;
  var p = _malloc(n);
  stringToUTF8(c.text, p, n);
  HEAPU32[text >> 2] = p;
  HEAP32[a >> 2] = c.a;
  HEAP32[b >> 2] = c.b;
  return c.id;
});

EM_JS(void, cvcgl_clip_arm, (const char *copy, int paste), {
  var C = window.__cvcglClip;
  C.arm = copy || paste ? {copy: copy ? UTF8ToString(copy) : null, paste: !!paste} : null;
});

EM_JS(int, cvcgl_clip_begin_read, (), {
  var C = window.__cvcglClip;
  var h;
  if (C.gesture && Date.now() - C.gesture.t < 3000)
    h = C.gesture.h; // the read the release over Paste started
  else
    h = C.read();
  C.gesture = null;
  var id = C.next++;
  C.reads[id] = h;
  return id;
});

// 0 pending, 1 done (its text is cvcgl_clip_read_text's), 2 failed or unknown.
EM_JS(int, cvcgl_clip_poll_read, (int id), {
  var h = window.__cvcglClip.reads[id];
  return h ? h.state : 2;
});

EM_JS(char *, cvcgl_clip_read_text, (int id), {
  var C = window.__cvcglClip;
  var s = C.reads[id] ? C.reads[id].text : '';
  delete C.reads[id];
  var n = lengthBytesUTF8(s) + 1;
  var p = _malloc(n);
  stringToUTF8(s, p, n);
  return p;
});

EM_JS(char *, cvcgl_clip_read, (), {
  var s = window.__cvcglClipText || '';
  var n = lengthBytesUTF8(s) + 1;
  var p = _malloc(n);
  stringToUTF8(s, p, n);
  return p;
});
// clang-format on

#elif defined(_WIN32)
// Nothing here: Dear ImGui core already implements the Win32 clipboard
// (OpenClipboard/CF_UNICODETEXT) as its default handler, so we forward to it
// rather than maintain a second copy. See canCopy()/canPaste().

#elif defined(__APPLE__)
// Implemented in Clipboard_mac.mm (NSPasteboard) when the Cocoa bits are built.
extern "C" bool cvcgl_mac_clip_set(const char *);
std::string cvcgl_mac_clip_get(); // the pasteboard's text, empty when it has none

#else
// ---- X11 -------------------------------------------------------------------
// X11 has no clipboard SERVER: a selection is owned by a live client, which
// answers requests for its contents. So "copy" means "become the owner of
// CLIPBOARD", and text vanishes when the app exits unless a clipboard manager
// takes over. That is X11's model, not a shortcut here.
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <cstring>
#include <mutex>
#include <thread>

namespace {

struct X11Clip {
  Display *dpy = nullptr;
  Window win = 0;
  Atom clipboard = 0, utf8 = 0, target = 0;
  std::string owned; // what we currently offer as CLIPBOARD owner
  bool ok = false;

  X11Clip() {
    dpy = XOpenDisplay(nullptr);
    if (!dpy)
      return;
    const int scr = DefaultScreen(dpy);
    // An unmapped 1x1 window is enough to own a selection and receive requests.
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, scr), 0, 0, 1, 1, 0, 0, 0);
    clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    utf8 = XInternAtom(dpy, "UTF8_STRING", False);
    target = XInternAtom(dpy, "CVCGL_CLIP", False);
    ok = true;
  }
  ~X11Clip() {
    if (dpy) {
      if (win)
        XDestroyWindow(dpy, win);
      XCloseDisplay(dpy);
    }
  }

  // Answer SelectionRequest events for as long as we own the selection. Called
  // opportunistically (non-blocking) so a paste from another app works while
  // the render loop keeps running.
  void pump() {
    if (!ok)
      return;
    while (XPending(dpy)) {
      XEvent ev;
      XNextEvent(dpy, &ev);
      if (ev.type != SelectionRequest)
        continue;
      const XSelectionRequestEvent &rq = ev.xselectionrequest;
      XSelectionEvent resp{};
      resp.type = SelectionNotify;
      resp.display = rq.display;
      resp.requestor = rq.requestor;
      resp.selection = rq.selection;
      resp.target = rq.target;
      resp.time = rq.time;
      resp.property = None;
      if (rq.target == utf8 || rq.target == XA_STRING) {
        XChangeProperty(dpy, rq.requestor, rq.property, rq.target, 8, PropModeReplace,
                        reinterpret_cast<const unsigned char *>(owned.c_str()),
                        static_cast<int>(owned.size()));
        resp.property = rq.property;
      }
      XSendEvent(dpy, rq.requestor, True, NoEventMask, reinterpret_cast<XEvent *>(&resp));
      XFlush(dpy);
    }
  }

  bool set(const std::string &s) {
    if (!ok)
      return false;
    owned = s;
    XSetSelectionOwner(dpy, clipboard, win, CurrentTime);
    XFlush(dpy);
    return XGetSelectionOwner(dpy, clipboard) == win;
  }

  std::string get() {
    if (!ok)
      return {};
    if (XGetSelectionOwner(dpy, clipboard) == win)
      return owned; // we own it: skip the round trip
    XConvertSelection(dpy, clipboard, utf8, target, win, CurrentTime);
    XFlush(dpy);
    // Bounded wait: the owner is another process and may be slow or gone. This
    // runs on the render thread, so a hang would freeze the app — cap it.
    for (int i = 0; i < 100; ++i) {
      XEvent ev;
      if (XCheckTypedWindowEvent(dpy, win, SelectionNotify, &ev)) {
        if (ev.xselection.property == None)
          return {};
        Atom type = 0;
        int fmt = 0;
        unsigned long items = 0, bytes = 0;
        unsigned char *data = nullptr;
        if (XGetWindowProperty(dpy, win, target, 0, 1 << 20, True, AnyPropertyType, &type, &fmt,
                               &items, &bytes, &data) == Success &&
            data) {
          std::string out(reinterpret_cast<char *>(data), items);
          XFree(data);
          return out;
        }
        return {};
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return {}; // timed out: better empty than frozen
  }
};

// An app's X connection for the clipboard: made on its first copy or paste and closed with the
// app. Each app is its own X client, so the one that copied last owns CLIPBOARD (another app of
// the process pasting asks it, as any other client would). The mutex serialises the app's calls:
// Xlib is not thread-safe on a connection without XInitThreads.
struct X11ClipSlot {
  static constexpr const char *app_slot = "cvc.gl.clipboard.x11";
  std::mutex m;
  X11Clip clip;
};

} // namespace
#endif

#ifdef CVC_ENABLE_IMGUI
#include <imgui.h>
#endif

namespace cvc {
namespace gl {
namespace clipboard {

// Under cvcGL's SDL window (SdlWindow.h) SDL's video is up, and its clipboard is the one to use on
// every desktop platform, Wayland included.
#if defined(CVC_ENABLE_SDL) && !defined(__EMSCRIPTEN__)
static bool sdl_clipboard() { return SDL_WasInit(SDL_INIT_VIDEO) != 0; }
#endif

bool set(cvc::app &app, const std::string &text) {
  (void)app; // the X11 clipboard's; the other platforms' need none
#if defined(CVC_ENABLE_SDL) && !defined(__EMSCRIPTEN__)
  if (sdl_clipboard())
    return SDL_SetClipboardText(text.c_str());
#endif
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  cvcgl_clip_write(text.c_str());
  return true;
#elif defined(_WIN32)
#ifdef CVC_ENABLE_IMGUI
  ImGui::SetClipboardText(text.c_str()); // imgui core's Win32 implementation
  return true;
#else
  (void)text;
  return false;
#endif
#elif defined(__APPLE__)
  return cvcgl_mac_clip_set(text.c_str());
#else
  X11ClipSlot &x = app.slot<X11ClipSlot>();
  std::lock_guard<std::mutex> lock(x.m);
  return x.clip.set(text);
#endif
}

std::string get(cvc::app &app) {
  (void)app; // the X11 clipboard's; the other platforms' need none
#if defined(CVC_ENABLE_SDL) && !defined(__EMSCRIPTEN__)
  if (sdl_clipboard()) {
    char *t = SDL_GetClipboardText();
    std::string s = t ? t : "";
    SDL_free(t);
    return s;
  }
#endif
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  char *p = cvcgl_clip_read();
  std::string s = p ? p : "";
  std::free(p);
  return s;
#elif defined(_WIN32)
#ifdef CVC_ENABLE_IMGUI
  const char *t = ImGui::GetClipboardText();
  return t ? t : "";
#else
  return {};
#endif
#elif defined(__APPLE__)
  return cvcgl_mac_clip_get();
#else
  X11ClipSlot &x = app.slot<X11ClipSlot>();
  std::lock_guard<std::mutex> lock(x.m);
  x.clip.pump(); // answer any pending requests before asking
  return x.clip.get();
#endif
}

bool canCopy() {
#if defined(_WIN32) && !defined(CVC_ENABLE_IMGUI)
  return false;
#else
  return true;
#endif
}

bool canPaste() {
#if defined(__EMSCRIPTEN__)
  // Only via a real paste event the page received — never an arbitrary read.
  return true;
#elif defined(_WIN32) && !defined(CVC_ENABLE_IMGUI)
  return false;
#else
  return true;
#endif
}

bool readIsAsync() {
#if defined(__EMSCRIPTEN__)
  return true;
#else
  return false;
#endif
}

void install() {
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
#endif
}

void arm(const std::string *copy, bool paste) {
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  cvcgl_clip_arm(copy ? copy->c_str() : nullptr, paste ? 1 : 0);
#else
  (void)copy;
  (void)paste;
#endif
}

int beginRead() {
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  return cvcgl_clip_begin_read();
#else
  return 0;
#endif
}

ReadState pollRead(int ticket, std::string &text) {
#if defined(__EMSCRIPTEN__)
  if (ticket <= 0)
    return ReadState::Failed;
  const int st = cvcgl_clip_poll_read(ticket);
  if (st == 0)
    return ReadState::Pending;
  char *p = cvcgl_clip_read_text(ticket); // spends the ticket either way
  if (st == 1)
    text = p ? p : "";
  std::free(p);
  return st == 1 ? ReadState::Done : ReadState::Failed;
#else
  (void)ticket;
  (void)text;
  return ReadState::Failed;
#endif
}

bool fieldMenuIsBrowsers() {
#if defined(__EMSCRIPTEN__)
  return true;
#else
  return false;
#endif
}

void armField(const Field *f) {
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  if (!f) {
    cvcgl_clip_arm_field(0, "", 0, 0, 0, 0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    return;
  }
  cvcgl_clip_arm_field(f->id, f->text.c_str(), f->a, f->b, f->masked ? 1 : 0, f->multiline ? 1 : 0,
                       f->rect[0], f->rect[1], f->rect[2], f->rect[3], f->view[0], f->view[1]);
#else
  (void)f;
#endif
}

bool fieldMenuTaken(unsigned id) {
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  return cvcgl_clip_field_taken(id) != 0;
#else
  (void)id;
  return false;
#endif
}

bool pollField(Field &out) {
#if defined(__EMSCRIPTEN__)
  cvcgl_clip_install();
  char *p = nullptr;
  int a = 0, b = 0;
  const unsigned id = cvcgl_clip_poll_field(&p, &a, &b);
  if (id == 0)
    return false;
  out.id = id;
  out.text = p ? p : "";
  std::free(p);
  out.a = a;
  out.b = b;
  return true;
#else
  (void)out;
  return false;
#endif
}

} // namespace clipboard
} // namespace gl
} // namespace cvc

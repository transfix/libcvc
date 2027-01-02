// ari-web.js — the loader of ari's browser pages (ari.html, ari_tvision.html; src/ari/web): an
// xterm.js terminal wired to the module's stdio. The page names the module, its label and its
// default document in data- attributes on <body>, so this file is the same for every page and the
// page has no inline code: it runs under script-src 'self' 'wasm-unsafe-eval'.
//
//   stdin  <- every byte xterm.js produces: keys, and SGR mouse reports once the program turns
//             them on
//   stdout -> xterm.js. Both backends end each frame with a NUL (Emscripten has no flush hook), so
//             bytes are buffered and written to the terminal per frame, or at the next animation
//             frame, one write at a time: the next once xterm.js has drawn the last.
//   resize -> _ftxui_on_resize(cols, rows), FTXUI's hook for the terminal size, and
//             _tvision_set_screen_size(cols, rows), tvision's, whichever the module exports.
//   look   <- Module.ariadneLook(json) when the document's look changes (docs/roadmap/
//             ARIADNE_THEMES.md 5.3): the terminal's colours (xterm.js's theme) and the page's
//             variables (ari-web.css) follow it; ariadneWeb.look keeps the last. A native theme
//             with no palette of its own (`default`) puts the page's own back.
//
// A warning while the document runs (a program that failed, an on_tick: or on_key: program that
// stopped or was given up) comes as Module.ariadneWarning(text) as it happens: the header shows the
// latest, ariadneWeb.warnings keeps them, and ari also prints it to stderr, so it is in the console
// and ariadneWeb.log. The terminal's bottom line shows it for a few seconds too.
//
// The document: ?src= (unless the page config pins its own), the config's src, or the page's
// default (data-default-src; empty: the document baked into the build). A document by URL is
// fetched by ari itself before it loads (cvc/ariadne/web_document.h).
(function () {
  'use strict';
  const page = document.body.dataset;
  const MODULE = page.module || 'ari';
  const LABEL = page.label || MODULE;
  const DEFAULT_SRC = page.defaultSrc || '';

  const statusEl = document.getElementById('status');
  // In the wasm demo gallery this page is <demo>/index.html (build-pages.py), so link back to it.
  // Served on its own it is <module>.html, with no gallery above it.
  if (location.pathname.endsWith('/')) document.getElementById('gallery').hidden = false;
  const setStatus = (text) => { statusEl.textContent = text; };

  // The browser gate (docs/roadmap/WASM_JSPI_EXCEPTIONS.md, JX4), arigl-web.js's check and text.
  // The module is built with wasm exceptions and JSPI and has no fallback, so a browser without
  // JSPI gets what it needs in place of the terminal, before anything downloads. Every browser on
  // an iPhone or iPad is WebKit, so there it is iOS 27 whichever browser it is.
  const missingJspi = () => {
    if (typeof WebAssembly === 'object' && typeof WebAssembly.Suspending === 'function' &&
        typeof WebAssembly.promising === 'function')
      return null;
    const ua = navigator.userAgent || '';
    const ios = /iPhone|iPad|iPod/.test(ua) ||
                (/Macintosh/.test(ua) && navigator.maxTouchPoints > 1); // iPadOS's desktop UA
    const versions = 'Chrome 137, Firefox 153 or Safari 27, or later';
    return ['This page needs a newer browser',
            'It runs on WebAssembly with JSPI (JavaScript Promise Integration), which this ' +
                'browser does not have.'].concat(ios ? [
      'On an iPhone or iPad every browser, Chrome and Firefox included, uses Safari\'s engine, ' +
          'so it needs iOS 27 or later (iPadOS 27 on an iPad): Settings > General > Software ' +
          'Update.',
      'On a computer: ' + versions + '.',
    ] : ['It needs ' + versions + ' (Edge 137 and other browsers built on Chrome 137 too).']);
  };
  const needs = missingJspi();
  if (needs) {
    window.ariadneWeb = {state: 'unsupported', needs, log: [], src: '', warnings: [],
                         text: () => needs.join('\n')};
    setStatus('needs a newer browser');
    const box = document.getElementById('term');
    box.id = 'needs';
    for (const [i, text] of needs.concat(['This browser: ' + navigator.userAgent]).entries()) {
      const p = document.createElement(i ? 'p' : 'h1');
      p.textContent = text;
      box.append(p);
    }
    box.lastChild.className = 'ua';
    document.title = 'Needs a newer browser — ' + document.title;
    return;
  }

  // The terminal's own colours, until a look gives others (Module.ariadneLook).
  const PAGE_THEME = { background: '#0f1115' };
  const PAGE_VARS = ['--bg', '--fg', '--dim', '--line', '--accent', '--bad'];
  const term = new Terminal({
    fontFamily: '"DejaVu Sans Mono", Menlo, Consolas, "Liberation Mono", monospace',
    fontSize: 14,
    scrollback: 0,
    macOptionIsMeta: true,
    theme: Object.assign({}, PAGE_THEME),
    allowProposedApi: true, // term.unicode (character widths, below)
  });
  const fit = new FitAddon.FitAddon();
  term.loadAddon(fit);
  // The WebGL renderer draws box-drawing glyphs itself (seamless window borders) and keeps up with
  // full-screen redraws. Loaded before open(), it is the terminal's renderer from the start, so
  // xterm.js never makes its DOM renderer, which injects <style> elements a style-src 'self'
  // policy refuses. Without WebGL xterm.js falls back to the DOM renderer.
  try {
    const webgl = new WebglAddon.WebglAddon();
    webgl.onContextLoss(() => webgl.dispose());
    term.loadAddon(webgl);
  } catch (e) {
    console.warn(LABEL + ': WebGL renderer unavailable, using the DOM renderer:', e);
  }
  // Character widths as ari counts them. xterm.js's own table is Unicode 6's, where an emoji (👥, 📬,
  // 🔔) takes one column; ari's backends give it two, as Unicode 9 and later do. A line with one then
  // ended a column short, and the window border after it with it. The Unicode 11 addon's table gives
  // it two.
  if (typeof Unicode11Addon !== 'undefined') {
    try {
      term.loadAddon(new Unicode11Addon.Unicode11Addon());
      term.unicode.activeVersion = '11';
    } catch (e) {
      console.warn(LABEL + ': Unicode 11 widths unavailable, an emoji may shift its line:', e);
    }
  }
  const termEl = document.getElementById('term');
  term.open(termEl);
  term.focus();
  // Pictures in real pixels: xterm.js's image addon draws Sixel and iTerm2 inline images. ari can't
  // ask the page what it draws, so the page config's flags say which ari sends (--graphics iterm,
  // or sixel with --cell-size); without them ari draws pictures in half-blocks and the addon has
  // nothing to do. No size reports: ari asks the terminal nothing in a browser.
  if (typeof ImageAddon !== 'undefined') {
    try {
      term.loadAddon(new ImageAddon.ImageAddon({enableSizeReports: false}));
    } catch (e) {
      console.warn(LABEL + ': image addon unavailable, pictures stay half-blocks:', e);
    }
  }
  // OSC 52 (ESC ] 52 ; c ; base64 BEL): a document's (clipboard-set TEXT). xterm.js leaves it to
  // the page. The browser writes the clipboard within the key press or click that ran the action
  // (its user activation lasts past the frame it takes). A read (`?`, a context menu's Paste,
  // docs/ARIADNE.md §5.28) is answered with navigator.clipboard.readText(), within the same click:
  // Chrome asks the user once for the permission, Firefox and Safari show their own Paste button.
  // The answer goes to the program as the terminal's would (the same escape, the text in base64);
  // a refused read sends nothing, and the program says to paste with Ctrl+V.
  //
  // A refused write copies again with the older copy command, from a hidden text box, still within
  // the click. The Clipboard API needs a permission that some hosts of a page never grant (the
  // Claude desktop app's browser pane refuses it, as an app's webview may), and those still let the
  // command copy; without it, a link the program said it copied never reached the clipboard.
  const copyByCommand = (text) => {
    const box = document.createElement('textarea');
    box.value = text;
    box.setAttribute('readonly', '');
    box.style.cssText = 'position:fixed;left:0;top:0;width:1px;height:1px;opacity:0';
    document.body.append(box);
    box.select();
    let copied = false;
    try {
      copied = document.execCommand('copy');
    } catch (e) {
      copied = false;
    }
    box.remove();
    term.focus(); // the text box took it
    if (!copied) console.warn(LABEL + ': the browser refused to copy to the clipboard');
  };
  const copyText = (text) => {
    if (navigator.clipboard && navigator.clipboard.writeText)
      navigator.clipboard.writeText(text).catch(() => copyByCommand(text));
    else
      copyByCommand(text);
  };
  term.parser.registerOscHandler(52, (data) => {
    const b64 = data.slice(data.indexOf(';') + 1);
    if (b64 === '?') {
      if (navigator.clipboard && navigator.clipboard.readText)
        navigator.clipboard.readText().then((text) => {
          let bin = '';
          for (const b of utf8.encode(text)) bin += String.fromCharCode(b);
          for (const b of utf8.encode('\x1b]52;c;' + btoa(bin) + '\x1b\\')) stdin.push(b);
        }, () => {});
      return true;
    }
    try {
      const bytes = Uint8Array.from(atob(b64), (c) => c.charCodeAt(0));
      copyText(new TextDecoder().decode(bytes));
    } catch (e) {
      console.warn(LABEL + ': a clipboard escape that is not base64:', e);
    }
    return true;
  });

  // stdin: what xterm.js produces, as bytes (UTF-8 for text; onBinary carries raw bytes, e.g. X10
  // mouse reports past column 95).
  const stdin = [];
  const utf8 = new TextEncoder();
  // While the program takes the mouse, a right-click is its own (its context menu, §5.28), not the
  // browser's.
  termEl.addEventListener('contextmenu', (e) => {
    if (term.modes && term.modes.mouseTrackingMode !== 'none') e.preventDefault();
  });
  term.onData((s) => { for (const b of utf8.encode(s)) stdin.push(b); });
  term.onBinary((s) => { for (let i = 0; i < s.length; ++i) stdin.push(s.charCodeAt(i) & 0xff); });

  // stdout: one terminal write per frame (the program ends each frame with a NUL). Anything
  // written without one goes out at the next animation frame. A frame with pictures in pixels
  // (Sixel, iTerm2) is a synchronized update (ESC [ ? 2026 h ... ESC [ ? 2026 l): ari sends the
  // pictures after the repaint's NUL, then ends the update. xterm.js 5.5 doesn't do synchronized
  // updates, so the page does: the whole update is one write. Split at the NUL, the pictures went
  // out with the next frame's repaint, which painted over them before the terminal showed them.
  const SYNC_ON = [0x1b, 0x5b, 0x3f, 0x32, 0x30, 0x32, 0x36, 0x68]; // ESC [ ? 2 0 2 6 h
  const SYNC_OFF = [0x1b, 0x5b, 0x3f, 0x32, 0x30, 0x32, 0x36, 0x6c]; // ESC [ ? 2 0 2 6 l
  const endsWith = (f, seq) => {
    if (f.length < seq.length) return false;
    for (let i = 0, j = f.length - seq.length; i < seq.length; ++i, ++j)
      if (f[j] !== seq[i]) return false;
    return true;
  };
  // One write at a time: the next goes to the terminal once xterm.js has parsed the last and drawn
  // it (term.write's callback, then an animation frame, which comes after the render that write
  // asked for); what comes meanwhile goes out as one write. xterm.js parses a write in a later task
  // and stops there until an async handler resolves: the image addon's iTerm2 handler waits for
  // createImageBitmap. A render already due then (the last write's) drew the new repaint, which had
  // dropped the old picture's cells, before the new picture was placed: a draw with no picture.
  // Sixel decodes at once, so only iTerm2 pictures went missing. A hidden page draws nothing, so
  // its writes go straight out.
  let writing = false;
  const queued = []; // byte arrays waiting for the last write to be drawn
  const joined = (parts) => {
    let n = 0;
    for (const p of parts) n += p.length;
    const all = new Uint8Array(n);
    n = 0;
    for (const p of parts) {
      all.set(p, n);
      n += p.length;
    }
    return all;
  };
  const write = (data) => {
    if (typeof data === 'string') data = utf8.encode(data);
    if (document.hidden) {
      if (queued.length) term.write(joined(queued.splice(0)));
      term.write(data);
      return;
    }
    if (writing) {
      queued.push(data);
      return;
    }
    writing = true;
    term.write(data, () => {
      let done = false;
      const next = () => {
        if (done) return;
        done = true;
        writing = false;
        if (queued.length) write(joined(queued.splice(0)));
      };
      requestAnimationFrame(next);
      // A page can get no animation frames while it counts as visible (an iframe out of view);
      // it draws nothing then either, and its writes still go out four times a second.
      setTimeout(next, 250);
    });
  };
  let inSync = false;
  let frame = [];
  const flush = () => {
    if (frame.length) {
      write(new Uint8Array(frame));
      frame = [];
    }
  };
  const flushLater = () => {
    flush();
    requestAnimationFrame(flushLater);
  };
  requestAnimationFrame(flushLater);
  let errLine = [];
  // What ari printed to stderr, shown in the terminal when it exits with an error; and, for a test
  // or the console, the page's state (loading, running, ended or failed) and the terminal's text.
  const errLog = [];
  const warnings = [];
  const state = window.ariadneWeb = {
    state: 'loading', log: errLog, src: '', warnings,
    text: () => {
      const b = term.buffer.active, out = [];
      for (let i = 0; i < b.length; ++i) out.push(b.getLine(i).translateToString(true));
      return out.join('\n');
    },
  };
  const showErrors = (headline) => {
    flush();
    write('\r\n\x1b[31m' + headline + '\x1b[0m\r\n');
    for (const l of errLog) write('\x1b[2m' + l.replace(/\n/g, '\r\n') + '\x1b[0m\r\n');
  };

  let started = false;
  const resize = () => {
    const dims = fit.proposeDimensions();
    if (!dims || !dims.cols || !dims.rows) return; // hidden or not laid out
    if (dims.cols !== term.cols || dims.rows !== term.rows) term.resize(dims.cols, dims.rows);
    if (!started) return;
    if (Module._ftxui_on_resize) Module._ftxui_on_resize(term.cols, term.rows);
    if (Module._tvision_set_screen_size) Module._tvision_set_screen_size(term.cols, term.rows);
  };

  const Module = window.Module = {
    arguments: [], // none: the baked document; configure() sets them for a document by URL
    stdin: () => (stdin.length ? stdin.shift() : null),
    stdout: (c) => {
      if (c === 0) {
        if (!inSync) flush();
        return;
      }
      frame.push(c);
      if (c === 0x68 && endsWith(frame, SYNC_ON)) {
        inSync = true;
      } else if (c === 0x6c && endsWith(frame, SYNC_OFF)) {
        inSync = false;
        flush();
      }
    },
    stderr: (c) => {
      if (c === 10) {
        const line = new TextDecoder().decode(new Uint8Array(errLine));
        console.warn(line);
        errLog.push(line);
        if (errLog.length > 200) errLog.shift();
        errLine = [];
      } else {
        errLine.push(c);
      }
    },
    onRuntimeInitialized() {
      // Runs before main: FTXUI and tvision size their screens from this.
      started = true;
      resize();
      new ResizeObserver(resize).observe(termEl);
      setStatus('running');
    },
    // While the document loads (cvc/ariadne/web_loading.h): the step it is on, in the header.
    ariadneLoading(text) { setStatus(text); },
    // The document is loaded (cvc/ariadne/web_document.h).
    ariadneRunning() {
      state.state = 'running';
      setStatus('running');
    },
    // The document's look (cvc/ariadne/ftxui_backend.cpp, ui_page_look_json): the terminal's
    // colours and the page's variables; the page's own for a native theme without a palette.
    ariadneLook(json) {
      let look;
      try {
        look = JSON.parse(json);
      } catch (e) {
        console.warn(LABEL + ': a look that is not JSON:', e);
        return;
      }
      state.look = look;
      const root = document.documentElement.style;
      if (look.native || !look.theme) {
        term.options.theme = Object.assign({}, PAGE_THEME);
        for (const k of PAGE_VARS) root.removeProperty(k);
        root.removeProperty('color-scheme');
        return;
      }
      term.options.theme = Object.assign({}, look.theme);
      for (const [k, v] of Object.entries(look.css || {}))
        if (PAGE_VARS.includes(k)) root.setProperty(k, v);
      root.setProperty('color-scheme', look.variant === 'light' ? 'light' : 'dark');
    },
    // A warning while it runs: the header shows the latest, its full text on hover.
    ariadneWarning(text) {
      warnings.push(text);
      if (warnings.length > 200) warnings.shift();
      const n = warnings.length;
      setStatus('warning: ' + text.replace(/^ari: /, '') + (n > 1 ? ' (' + n + ' warnings)' : ''));
      statusEl.title = text;
      statusEl.classList.add('warning');
    },
    onExit(code) {
      state.state = code === 0 ? 'ended' : 'failed';
      if (code !== 0 && errLog.length)
        showErrors(LABEL + ' could not run ' + (state.src || 'its document') + ':');
      flush();
      write('\r\n\x1b[2m[' + LABEL + ' exited with status ' + code + ']\x1b[0m\r\n');
      statusEl.textContent = '';
      statusEl.classList.remove('warning');
      const again = document.createElement('button');
      again.textContent = 'run again';
      again.addEventListener('click', () => location.reload());
      statusEl.append('exited ', again);
    },
    onAbort(what) {
      state.state = 'failed';
      flush();
      setStatus('aborted: ' + what);
    },
  };

  // The page config (arigl-web's: docs/CVCGL_WASM.md lists its keys).
  const loadConfig = async () => {
    if (window.ARIADNE_CONFIG) return window.ARIADNE_CONFIG;
    let r;
    try {
      r = await fetch('ariadne.config.json', {cache: 'no-cache', credentials: 'same-origin'});
    } catch (e) {
      return {};
    }
    if (r.status === 404) return {};
    if (!r.ok) throw new Error('ariadne.config.json: HTTP ' + r.status);
    return r.json();
  };
  const list = (v, name) => {
    if (v === undefined || v === null) return [];
    if (!Array.isArray(v) || v.some((x) => typeof x !== 'string'))
      throw new Error('config "' + name + '" must be a list of strings');
    return v;
  };
  // device_identity, as arigl-web's: a random id and key for this browser, made once and kept in
  // localStorage (per site, cleared with the site's data), as CVC_DEVICE_ID / CVC_DEVICE_KEY. A
  // move between ari proves this page by that key (--move-key device; ARIADNE_SHELL_SH17.md
  // 4.15). Where storage is unavailable they last this page load only.
  const kept = (name, bytes) => {
    const fresh = () => {
      const b = new Uint8Array(bytes);
      crypto.getRandomValues(b);
      return Array.from(b, (x) => x.toString(16).padStart(2, '0')).join('');
    };
    try {
      let v = localStorage.getItem(name);
      if (!new RegExp('^[0-9a-f]{' + 2 * bytes + '}$').test(v || '')) {
        v = fresh();
        localStorage.setItem(name, v);
      }
      return v;
    } catch (e) {
      try { return fresh(); } catch (e2) { return ''; }
    }
  };
  const configure = async () => {
    const config = await loadConfig();
    const params = new URLSearchParams(location.search);
    const src = (config.src_param !== false && params.get('src')) || config.src || DEFAULT_SRC;
    if (!src) return; // the baked document
    const url = new URL(src, location.href);
    url.hash = '';
    state.src = url.href;
    document.getElementById('doc').textContent = url.pathname;
    if (config.title) document.title = String(config.title);
    // {origin} in a flag or a config argument is this page's origin (e.g. an app's own server,
    // --instance {origin}). Not in the URL's ?arg=: those are taken as given.
    const here = (s) => s.split('{origin}').join(location.origin);
    const flags = list(config.flags, 'flags').map(here);
    // The terminal's cell size, which only this page knows (ari asks the terminal nothing in a
    // browser): --cell-size, measured once the terminal has its size, unless the config gives one.
    // A picture's rows follow the cell's shape, so it keeps its own: without it ari takes 8 x 16,
    // and on a 7 x 17 cell every picture was a fifth too tall. Sixel pictures go pixel for pixel,
    // cut to the cell, so they get it in CSS pixels (ari keeps cutting at this size: after a zoom
    // the pictures keep their pixels and no longer fill their cells exactly). Otherwise it is in
    // device pixels, as xterm.js draws a cell: whole numbers, so the shape is exact, and an iTerm2
    // picture is sent at the screen's resolution, which the terminal scales to its cells.
    const g = flags.indexOf('--graphics');
    if (!flags.includes('--cell-size')) {
      const k = g >= 0 && flags[g + 1] === 'sixel' ? 1 : window.devicePixelRatio || 1;
      const screen = termEl.querySelector('.xterm-screen');
      const box = screen && screen.getBoundingClientRect();
      const w = box && term.cols ? Math.round(box.width * k / term.cols) : 0;
      const h = box && term.rows ? Math.round(box.height * k / term.rows) : 0;
      if (w > 0 && h > 0) flags.push('--cell-size', w + 'x' + h);
    }
    Module.arguments = ['run'].concat(flags, [url.href], list(config.args, 'args').map(here),
                                      params.getAll('arg'));
    const env = Object.assign({}, config.env || {});
    if (config.device_identity === true) {
      const id = kept('cvc.device_id', 16), key = kept('cvc.device_key', 32);
      if (id) env.CVC_DEVICE_ID = id;
      if (key) env.CVC_DEVICE_KEY = key;
    }
    env.CVC_ARIADNE_SRC_ORIGINS = list(config.src_origins, 'src_origins').join(' ');
    env.CVC_ARIADNE_PRELOAD = list(config.preload, 'preload').join('\n');
    Module.preRun = [() => { for (const [k, v] of Object.entries(env)) ENV[k] = String(v); }];
  };

  // Start the program only once the terminal has its real size: xterm.css and the font must be in
  // before fit can measure a cell; otherwise the first frames are drawn at a bogus size.
  //
  // Both files are fetched revalidated (cache: 'no-cache'), so a redeploy never pairs a cached
  // <module>.js with a new <module>.wasm. The wasm goes to the runtime directly
  // (Module.wasmBinary); the glue then loads from the copy just revalidated.
  const start = async () => {
    fit.fit();
    const get = async (name) => {
      const r = await fetch(name, {cache: 'no-cache'});
      if (!r.ok) throw new Error('HTTP ' + r.status + ' fetching ' + name);
      return r;
    };
    try {
      await configure();
      setStatus('loading ' + MODULE + '.wasm…');
      Module.wasmBinary = new Uint8Array(await (await get(MODULE + '.wasm')).arrayBuffer());
      await get(MODULE + '.js');
      const script = document.createElement('script');
      script.src = MODULE + '.js';
      script.addEventListener('error', () => setStatus('load failed: ' + MODULE + '.js'));
      document.body.append(script);
    } catch (e) {
      state.state = 'failed';
      setStatus('load failed: ' + ((e && e.message) || e));
      write('\x1b[31m' + ((e && e.message) || e) + '\x1b[0m\r\n');
    }
  };
  window.addEventListener('load', () => document.fonts.ready.then(start));
})();

// arigl-web.js — the arigl-web page's loader (arigl-web.html, which documents the config): read
// the config, resolve ?src= against the page, then start arigl.js on arigl.wasm with the command
// line `arigl run <config flags> <src URL> <document args>`. arigl fetches the document and the
// files it imports (cvc/ariadne/web_document.h) and calls back: Module.ariadneLoading(text) for
// each step of the load (the loading screen's status, cvc/ariadne/web_loading.h),
// Module.ariadneRunning when the document is loaded and its first frame drawn,
// Module.ariadneWarning(text) for each warning while it runs (shown in the
// corner for a few seconds; a click dismisses it), Module.ariadneExit(status) when it stops. A
// failure shows the error screen with everything arigl printed.
//
// The script tag may name another build of the shell: data-module="ariglx" starts ariglx.js on
// ariglx.wasm (ariglx-web, arigl with an embedded Python), and data-python="python312.zip" fetches
// that zip with it and writes it to /py/lib/python312.zip, the interpreter's stdlib and pure-Python
// packages, before the module starts.
(function () {
  'use strict';
  const tag = document.currentScript;
  const MODULE = (tag && tag.dataset.module) || 'arigl';
  const PYTHON_ZIP = (tag && tag.dataset.python) || '';
  const overlay = document.getElementById('overlay');
  const statusEl = document.getElementById('status');
  const detailsEl = document.getElementById('details');
  const canvas = document.getElementById('canvas');
  canvas.addEventListener('click', () => canvas.focus());
  // Right-click belongs to the document (Ariadne's context menus): keep the browser's menu off it.
  canvas.addEventListener('contextmenu', e => e.preventDefault());

  const stderrTail = []; // what arigl said, for the error page
  let failed = false;
  let srcShown = '';
  // For a test or a console: loading, running, ended or failed, what arigl printed, the warnings
  // while the document ran, and the UI it drew once a test asks (watchUi, in boot).
  const warnings = [];
  const state = window.ariadneWeb = {state: 'loading', log: stderrTail, src: '', warnings};
  const warningEl = document.getElementById('warning');
  let warningTimer = 0;
  warningEl.addEventListener('click', () => { warningEl.hidden = true; });

  // The browser gate, before anything downloads (below).
  const needs = missingJspi();
  if (needs) {
    unsupported(needs);
    return;
  }

  // Browsers suspend an AudioContext made before the user has touched the page (autoplay policy),
  // and SDL's audio output (a document's sound, a conference peer's mic) is one: wrap the
  // constructor before arigl.js makes any, keep every context, and resume them on the first click,
  // key or touch. Harmless where SDL resumes its own.
  (function () {
    const Orig = window.AudioContext || window.webkitAudioContext;
    if (!Orig) return;
    const live = [];
    function Tracked() {
      const c = new Orig(...arguments);
      live.push(c);
      return c;
    }
    Tracked.prototype = Orig.prototype;
    try { window.AudioContext = Tracked; } catch (e) {}
    try { if (window.webkitAudioContext) window.webkitAudioContext = Tracked; } catch (e) {}
    const resume = () => {
      for (const c of live)
        try { if (c.state === 'suspended') c.resume(); } catch (e) {}
    };
    for (const ev of ['pointerdown', 'keydown', 'touchend'])
      window.addEventListener(ev, resume, {capture: true, passive: true});
  })();

  function status(text) { statusEl.textContent = text; }

  // The browser gate (docs/roadmap/WASM_JSPI_EXCEPTIONS.md, JX4). The module is built with wasm
  // exceptions and JSPI and has no fallback, so a browser without JSPI would fail part way through
  // the load. Null when the browser has it; otherwise what to say instead, a headline and then
  // paragraphs. Every browser on an iPhone or iPad is WebKit, so there it is iOS 27 whichever
  // browser it is. ari-web.js and the inline pages carry the same check and text.
  function missingJspi() {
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
  }

  // The gate's page in place of the loading screen: what the browser needs, then its user agent.
  // Text only.
  function unsupported(lines) {
    state.state = 'unsupported';
    state.needs = lines;
    overlay.classList.add('unsupported');
    status(lines[0]);
    const box = document.createElement('div');
    box.id = 'needs';
    for (const text of lines.slice(1).concat(['This browser: ' + navigator.userAgent])) {
      const p = document.createElement('p');
      p.textContent = text;
      box.appendChild(p);
    }
    box.lastChild.className = 'ua';
    statusEl.after(box);
    document.title = 'Needs a newer browser — ' + document.title;
  }

  // The error page: what went wrong in one line, then everything arigl printed. Text only.
  function fail(headline) {
    if (failed) return;
    failed = true;
    state.state = 'failed';
    overlay.classList.remove('hidden', 'ended');
    overlay.classList.add('failed');
    const said = stderrTail.filter(l => /^arigl(x)?: /.test(l) && !/^arigl(x)?: warning: /.test(l));
    status(headline + (said.length ? ' — ' + said[said.length - 1].replace(/^arigl(x)?: /, '') : ''));
    detailsEl.textContent = (srcShown ? 'document: ' + srcShown + '\n\n' : '') +
                            (stderrTail.length ? stderrTail.join('\n') : '(' + MODULE + ' printed nothing)');
    document.title = 'Error — ' + document.title;
  }

  async function loadConfig() {
    if (window.ARIADNE_CONFIG) return window.ARIADNE_CONFIG;
    let r;
    try {
      r = await fetch('ariadne.config.json', {cache: 'no-cache', credentials: 'same-origin'});
    } catch (e) {
      return {};
    }
    if (r.status === 404) return {};
    if (!r.ok) throw new Error('ariadne.config.json: HTTP ' + r.status);
    try {
      return await r.json();
    } catch (e) {
      throw new Error('ariadne.config.json is not JSON: ' + e.message);
    }
  }

  function list(v, name) {
    if (v === undefined || v === null) return [];
    if (!Array.isArray(v) || v.some(x => typeof x !== 'string'))
      throw new Error('config "' + name + '" must be a list of strings');
    return v;
  }

  // The config's placeholders, in flags, config arguments and env values: {origin} is this page's
  // origin (https://host), {ws_origin} the same host as a WebSocket origin (wss:// on an https
  // page, ws:// on http), {random} five random characters, the same everywhere in one page load.
  const random = Math.random().toString(36).slice(2, 7).padEnd(5, '0');
  const wsOrigin = (location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host;
  let docDir = '/'; // {doc_dir}: the document's directory, once boot() has resolved it
  function fill(s) {
    return s.split('{origin}').join(location.origin).split('{ws_origin}').join(wsOrigin)
        .split('{random}').join(random).split('{doc_dir}').join(docDir);
  }

  // url_env / fragment_env: which parameters of the page's URL (its query, or its #fragment, which
  // the browser never sends to a server) may set which variable of the module's environment, and
  // how. A rule is the variable's name, or {env, match, value, max}: the value is trimmed and cut
  // to `max` characters (256), must match the regular expression `match` when one is given, and
  // `value`, when given, is what is set instead (a switch: ?synthetic=1 sets "1"). Anything the
  // config does not name is ignored, so a link can only set what the config allows.
  function envRules(spec, name) {
    if (spec === undefined || spec === null) return [];
    if (typeof spec !== 'object' || Array.isArray(spec))
      throw new Error('config "' + name + '" must be an object');
    return Object.entries(spec).map(([param, rule]) => {
      if (typeof rule === 'string') rule = {env: rule};
      if (!rule || typeof rule !== 'object' || typeof rule.env !== 'string' || !rule.env)
        throw new Error('config "' + name + '.' + param + '" must name an env variable');
      let re = null;
      if (rule.match !== undefined) {
        try {
          re = new RegExp(String(rule.match));
        } catch (e) {
          throw new Error('config "' + name + '.' + param + '.match": ' + e.message);
        }
      }
      const max = Number(rule.max) > 0 ? Number(rule.max) : 256;
      const value = rule.value === undefined ? undefined : String(rule.value);
      return {param, env: rule.env, re, max, value};
    });
  }
  function applyEnvRules(rules, from, where, env) {
    for (const r of rules) {
      const raw = from.get(r.param);
      if (raw === null) continue;
      const v = raw.trim().slice(0, r.max);
      if (!v) continue;
      if (r.re && !r.re.test(v)) {
        console.warn('arigl-web: ' + where + r.param + '= ignored: it does not match ' + r.re);
        continue;
      }
      env[r.env] = r.value === undefined ? v : r.value;
    }
  }

  // device_identity: a random id and key for this browser, made once and kept in localStorage
  // (per site, cleared with the site's data); arigl reads them as CVC_DEVICE_ID / CVC_DEVICE_KEY
  // (a conference relay shows the device and pins its key). Where storage is unavailable (blocked,
  // a sandboxed frame) they last this page load only.
  function kept(name, bytes) {
    const fresh = () => {
      const b = new Uint8Array(bytes);
      crypto.getRandomValues(b);
      return Array.from(b, x => x.toString(16).padStart(2, '0')).join('');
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
  }

  // fullscreen_button: a small button in the corner that puts the page in and out of fullscreen
  // (best on a phone).
  function addFullscreenButton() {
    const b = document.createElement('button');
    b.id = 'fullscreen';
    b.type = 'button';
    b.title = 'Fullscreen';
    b.textContent = '\u26f6'; // a fullscreen symbol
    b.addEventListener('click', () => {
      const el = document.documentElement;
      if (!document.fullscreenElement)
        (el.requestFullscreen || el.webkitRequestFullscreen).call(el);
      else
        document.exitFullscreen();
      canvas.focus();
    });
    document.body.appendChild(b);
    document.addEventListener('fullscreenchange',
                              () => setTimeout(() => window.dispatchEvent(new Event('resize')), 60));
  }

  // Download the files the module needs before it starts, together, with one progress line.
  //
  // Each is asked for with cache: 'no-cache', so a cached copy is revalidated (a second visit costs
  // a 304). A download that breaks off is fetched again past the browser's cache, cache: 'reload'
  // (a fresh copy that replaces the cached one), up to RETRIES more times. That covers a dropped
  // connection, and Firefox resuming a partial copy left in its cache by a load that was cut
  // off: on GitHub Pages that resumed body can break ("Error in input stream") on every load until
  // the copy is gone, and a fetch past the cache gets the whole file. A file that still breaks
  // fails the page with its name, how much of it arrived and the browser's own words, and the
  // other downloads stop.
  const RETRIES = 2;
  const MB = n => (n / 1048576).toFixed(1);
  async function download(names) {
    const got = names.map(() => 0);
    const again = names.map(() => false);
    const stop = new AbortController();
    const show = () => {
      if (failed || stop.signal.aborted) return; // the error line stays
      const retrying = names.filter((_, i) => again[i]);
      status('Downloading ' + names.join(' and ') + ' — ' + MB(got.reduce((a, b) => a + b, 0)) +
             ' MB' + (retrying.length ? ' (again: ' + retrying.join(', ') + ')' : ''));
    };
    const files = Promise.all(names.map(async (name, i) => {
      let last = null;
      for (let attempt = 0; attempt <= RETRIES; attempt++) {
        if (attempt) {
          again[i] = true;
          got[i] = 0;
          show();
          await new Promise(r => setTimeout(r, 500 * attempt));
        }
        let resp;
        try {
          resp = await fetch(name, {cache: attempt ? 'reload' : 'no-cache', signal: stop.signal});
        } catch (e) {
          if (stop.signal.aborted) throw e;
          last = {what: 'could not be fetched', error: e, got: 0, size: 0};
          continue;
        }
        // A refusal is the server's answer, not a broken download: it is not asked again.
        if (!resp.ok) throw new Error('HTTP ' + resp.status + ' fetching ' + name);
        // The file's size, when the bytes read are the bytes sent (no Content-Encoding).
        const size = resp.headers.get('content-encoding') ? 0 :
                     Number(resp.headers.get('content-length')) || 0;
        const chunks = [];
        try {
          const reader = resp.body.getReader();
          for (;;) {
            const {done, value} = await reader.read();
            if (done) break;
            chunks.push(value);
            got[i] += value.length;
            show();
          }
          if (size && got[i] !== size)
            throw new Error('the body ended at ' + got[i] + ' of ' + size + ' bytes');
        } catch (e) {
          if (stop.signal.aborted) throw e;
          last = {what: 'broke off', error: e, got: got[i], size};
          continue;
        }
        const buf = new Uint8Array(got[i]);
        let off = 0;
        for (const c of chunks) { buf.set(c, off); off += c.length; }
        return buf;
      }
      const of = last.size ? ' of ' + MB(last.size) : '';
      const where = last.got ? ' after ' + MB(last.got) + of + ' MB' : '';
      throw new Error('downloading ' + name + ' ' + last.what + where + ', ' + (RETRIES + 1) +
                      ' tries (' + ((last.error && last.error.message) || last.error) + '). ' +
                      'Reload the page to try again; if it keeps failing, clear this ' +
                      'site\'s data.');
    }));
    // The first failure is the page's; the others' downloads are not wanted any more.
    return files.catch(e => {
      stop.abort();
      throw e;
    });
  }

  // Download the module's .wasm (and the Python zip), then start its .js on it.
  async function startModule(Module) {
    const names = [MODULE + '.wasm'].concat(PYTHON_ZIP ? [PYTHON_ZIP] : []);
    const files = await download(names);
    Module.wasmBinary = files[0];
    let zip = files[1];
    if (zip) {
      // The interpreter's home is /py: CPython puts <home>/lib/python312.zip on sys.path. The
      // file system keeps its own copy, so this one goes.
      Module.preRun.push(() => {
        FS.mkdirTree('/py/lib');
        FS.writeFile('/py/lib/python312.zip', zip);
        zip = null;
      });
    }
    status('Starting…');
    window.Module = Module;
    const s = document.createElement('script');
    s.src = MODULE + '.js';
    s.onerror = () => fail('Could not load ' + MODULE + '.js');
    document.body.appendChild(s);
  }

  async function boot() {
    const config = await loadConfig();
    if (typeof config !== 'object' || Array.isArray(config))
      throw new Error('the page config must be a JSON object');
    if (config.title) document.title = String(config.title);
    const params = new URLSearchParams(location.search);
    const src = (config.src_param !== false && params.get('src')) || config.src || 'main.ari';
    let srcUrl;
    try {
      srcUrl = new URL(src, location.href);
    } catch (e) {
      throw new Error('src "' + src + '" is not a URL');
    }
    srcUrl.hash = '';
    srcShown = state.src = srcUrl.href;
    // Where the document and its preload land in the module's filesystem: their URL's path.
    docDir = srcUrl.pathname.replace(/[^/]*$/, '');
    // The placeholders (fill) in a flag, a config argument or an env value, e.g. an app's own
    // server: --instance {origin}, or a relay at {ws_origin}/ws. Not in the URL's ?arg=: those
    // are taken as given.
    const flags = list(config.flags, 'flags').map(fill);
    const args = list(config.args, 'args').map(fill).concat(params.getAll('arg'));
    const env = {};
    if (config.env !== undefined && config.env !== null) {
      if (typeof config.env !== 'object' || Array.isArray(config.env))
        throw new Error('config "env" must be an object');
      for (const [k, v] of Object.entries(config.env)) env[k] = fill(String(v));
    }
    // What the URL may set (url_env, fragment_env), then the device; the page's own keys last, so
    // no rule can set those.
    applyEnvRules(envRules(config.url_env, 'url_env'), params, '?', env);
    applyEnvRules(envRules(config.fragment_env, 'fragment_env'),
                  new URLSearchParams(location.hash.replace(/^#/, '')), '#', env);
    if (config.device_identity === true) {
      const id = kept('cvc.device_id', 16), key = kept('cvc.device_key', 32);
      if (id) env.CVC_DEVICE_ID = id;
      if (key) env.CVC_DEVICE_KEY = key;
    }
    env.CVC_ARIADNE_SRC_ORIGINS = list(config.src_origins, 'src_origins').join(' ');
    env.CVC_ARIADNE_PRELOAD = list(config.preload, 'preload').join('\n');
    if (config.fullscreen_button === true) addFullscreenButton();

    const Module = {
      canvas,
      arguments: ['run'].concat(flags, [srcUrl.href], args),
      print: t => console.log(t),
      printErr: t => {
        stderrTail.push(t);
        if (stderrTail.length > 400) stderrTail.shift();
        console.error(t);
      },
      setStatus: t => { if (t && !failed) status(t); },
      preRun: [() => { for (const [k, v] of Object.entries(env)) ENV[k] = String(v); }],
      onRuntimeInitialized() { status('Loading ' + srcUrl.pathname + '…'); },
      // While the document loads (cvc/ariadne/web_loading.h): the step it is on. A document loaded
      // in place of a running one brings the loading screen back until it runs.
      ariadneLoading(text) {
        if (failed) return;
        overlay.classList.remove('hidden');
        status(text);
      },
      // The document is loaded and its first frame drawn (cvc/ariadne/web_document.h): take the
      // loading screen down.
      ariadneRunning() {
        if (failed) return;
        state.state = 'running';
        overlay.classList.add('hidden');
        canvas.focus();
      },
      // A warning while it runs (a program that stopped, say): the latest, for a few seconds. arigl
      // prints it to stderr as well, so it is in the console and ariadneWeb.log.
      ariadneWarning(text) {
        warnings.push(text);
        if (warnings.length > 200) warnings.shift();
        const n = warnings.length;
        warningEl.textContent = text + (n > 1 ? '  (' + n + ' warnings)' : '');
        warningEl.hidden = false;
        clearTimeout(warningTimer);
        warningTimer = setTimeout(() => { warningEl.hidden = true; }, 8000);
      },
      // arigl stopped: status 0 is the document quitting, anything else an error.
      ariadneExit(code) {
        if (code !== 0) {
          fail('Could not run ' + srcUrl.pathname);
          return;
        }
        state.state = 'ended';
        overlay.classList.remove('hidden');
        overlay.classList.add('ended');
        status(document.title + ' has ended. Reload the page to start it again.');
      },
      onAbort: what => fail(MODULE + ' stopped: ' + what),
      // The UI's report, each frame once watchUi has asked for it (below).
      ariadneUi(json) { state.ui = JSON.parse(json); },
    };
    // For a test that drives the UI through the page's own input (the arigl-web smoke): from the
    // next frame on, ariadneWeb.ui is what arigl drew in the last one, {frame, display: [w, h],
    // focus, menus: [{label, rect: [x0, y0, x1, y1]}], state: {key: value or null}}: ImGui's
    // screen size (the rects' units), the window with the keys ("title###id"), each menu title and
    // item it drew with its rect, and the value of each of KEYS (state keys under the document's
    // prefix). watchUi() with no keys reports the rest; watchUi(null) stops the reports.
    state.watchUi = keys => {
      Module.ariadneUiKeys = keys === null ? undefined : [].concat(keys || []).map(String);
      if (keys === null) state.ui = null;
    };
    await startModule(Module);
  }

  boot().catch(e => fail('Could not start: ' + ((e && e.message) || e)));
})();

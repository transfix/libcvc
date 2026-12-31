// arigl_web_gamepad.mjs — held keys and a gamepad as state in arigl-web, and what a page that loses
// the focus or is hidden does to them (docs/roadmap/ARIADNE_CANVAS_CV10.md 5.4), in a real
// (headless) Chrome. The gamepad is the page's own: navigator.getGamepads answers with one this
// test holds, laid out as the browser's standard mapping.
//
//   node arigl_web_gamepad.mjs --web <share/arigl-web> --chrome <chrome or chromium> [--isolated]
//
// It serves the package with a document of its own on 127.0.0.1, whose on_tick: prints
// ariadne.input.keys and ariadne.input.pad when either changes, and:
//
//   1. a gamepad's button and its left stick are at ariadne.input.pad by SdlGamepad's names, and
//      follow it as it moves;
//   2. W held is in ariadne.input.keys;
//   3. the window's blur empties both, with W and the stick still held, and as it gets the focus
//      again the gamepad's readings come back and the key's do not (it is up until pressed again);
//   4. behind another tab the page is hidden, and both are emptied there; in front again, the
//      gamepad's readings come back;
//   5. a page loaded behind another tab, which never had the focus, runs its document (it draws
//      its first frame, so its loading screen comes down, and then none while hidden) and reads no
//      gamepad until it is in front;
//   6. nor does a page in sight that never had the focus, covered and uncovered again, until it has
//      it.
//
// What the document prints (Module.print) is captured from the console. Exit status 0 when every
// step passes.

import {spawn} from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import {child, stopChildren, tempDir} from './tmp_dirs.mjs';

const argv = process.argv.slice(2);
const opt = name => {
  const i = argv.indexOf(name);
  return i >= 0 ? argv[i + 1] : undefined;
};
const WEB = opt('--web'), CHROME = opt('--chrome');
const ISOLATED = argv.includes('--isolated');
if (!WEB || !CHROME) {
  console.error('usage: arigl_web_gamepad.mjs --web DIR --chrome PATH [--isolated]');
  process.exit(2);
}
const TIMEOUT_MS = Number(process.env.ARIGL_WEB_SMOKE_TIMEOUT_MS || 180000);

const DOC = `meta:
  name: gamepad
state:
  seen: ""
on_tick: |
  (let ((now (str-concat "in=" (state-get "ariadne.input.keys") " "
                         (state-get "ariadne.input.pad"))))
    (if (= now (state-get "seen"))
        nil
        (begin (state-set "seen" now) (print now))))
windows:
  - window: Gamepad
    pos: [40, 40]
    size: [260, 90]
    children:
      - text: held input
`;
const TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
               '.wasm': 'application/wasm', '.json': 'application/json'};
const ISOLATION = ISOLATED ? {'Cross-Origin-Opener-Policy': 'same-origin',
                              'Cross-Origin-Embedder-Policy': 'require-corp',
                              'Cross-Origin-Resource-Policy': 'same-origin'} : {};
const server = http.createServer((req, res) => {
  const p = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  if (p === '/pad/main.ari') {
    res.writeHead(200, {'Content-Type': 'text/plain', 'Cache-Control': 'no-cache', ...ISOLATION});
    res.end(DOC);
    return;
  }
  const name = p === '/pad/' ? 'index.html' : p.startsWith('/pad/') ? p.slice(5) : null;
  const f = name && !name.includes('..') ? path.join(WEB, name) : null;
  if (!f || !fs.existsSync(f) || !fs.statSync(f).isFile()) {
    res.writeHead(404, {'Content-Type': 'text/plain', ...ISOLATION});
    res.end('not found');
    return;
  }
  res.writeHead(200, {'Content-Type': TYPES[path.extname(f)] || 'application/octet-stream',
                      'Cache-Control': 'no-cache', ...ISOLATION});
  fs.createReadStream(f).pipe(res);
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const ORIGIN = `http://127.0.0.1:${server.address().port}`;

const profile = tempDir('arigl-web-gamepad-'); // removed at exit, however the test ends
const chrome = child(spawn(CHROME, [
  '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
  '--no-first-run', '--no-default-browser-check', '--no-sandbox',
  '--enable-unsafe-swiftshader', '--use-angle=swiftshader', '--ignore-gpu-blocklist',
  // Chrome 158-159's renderer SIGSEGV on a JSPI stack: see arigl_web_smoke.mjs's startChrome.
  '--enable-features=StackScanMaxFramePointerToStackEndGap',
  '--window-size=1024,768', 'about:blank'], {stdio: ['ignore', 'ignore', 'pipe']}));
const devtools = await new Promise((resolve, reject) => {
  let err = '';
  const t = setTimeout(() => reject(new Error('Chrome did not start:\n' + err)), 30000);
  chrome.stderr.on('data', d => {
    err += d;
    const m = /DevTools listening on (ws:\/\/[^\s]+)/.exec(err);
    if (m) { clearTimeout(t); resolve(new URL(m[1])); }
  });
  chrome.on('exit', c => reject(new Error(`Chrome exited (${c}):\n` + err)));
});

async function connect(wsUrl) {
  const ws = new WebSocket(wsUrl);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
  let id = 0;
  const pending = new Map();
  ws.onmessage = e => {
    const m = JSON.parse(e.data);
    if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
  };
  const send = (method, params = {}) => new Promise(res => {
    pending.set(++id, res);
    ws.send(JSON.stringify({id, method, params}));
  });
  return {ws, send};
}
const browser = await connect(devtools.href);
const r = await fetch(`http://${devtools.host}/json/new?about:blank`, {method: 'PUT'});
const target = await r.json();
const page = await connect(target.webSocketDebuggerUrl);
const evaluate = async expr => {
  const m = await page.send('Runtime.evaluate', {expression: expr, returnByValue: true,
                                                 awaitPromise: true});
  if (m.result && m.result.exceptionDetails)
    throw new Error(expr + ': ' + JSON.stringify(m.result.exceptionDetails));
  return m.result && m.result.result ? m.result.result.value : undefined;
};
await page.send('Page.enable');
// The page is in front for real: DevTools' focus emulation would keep it shown behind another tab.
await page.send('Page.bringToFront');
await page.send('Page.addScriptToEvaluateOnNewDocument', {source: `(() => {
window.__out = [];
window.__draws = 0; // the page's WebGL draws and clears
for (const C of [window.WebGLRenderingContext, window.WebGL2RenderingContext])
  if (C) for (const m of ['clear', 'drawArrays', 'drawElements', 'drawArraysInstanced',
                          'drawElementsInstanced', 'drawRangeElements']) {
    const f = C.prototype[m];
    if (f) C.prototype[m] = function() { ++window.__draws; return f.apply(this, arguments); };
  }
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
const pad = {id: 'A pad for a test (STANDARD GAMEPAD)', index: 0, connected: true,
             mapping: 'standard', timestamp: 1, axes: [0, 0, 0, 0],
             buttons: Array.from({length: 17}, () => ({pressed: false, touched: false, value: 0}))};
navigator.getGamepads = () => [pad, null, null, null];
if (location.search.includes('unfocused')) // a page in sight beside the window in use
  document.hasFocus = () => !!window.__focused;
window.__pad = (axes, buttons) => {
  pad.axes = axes;
  pad.buttons = pad.buttons.map((b, i) => {
    const on = buttons.includes(i);
    return {pressed: on, touched: on, value: on ? 1 : 0};
  });
  pad.timestamp = performance.now();
};
})();`});

const sleep = ms => new Promise(r => setTimeout(r, ms));
const until = async (what, check, ms = TIMEOUT_MS) => {
  const end = Date.now() + ms;
  for (;;) {
    const v = await check();
    if (v) return v;
    if (Date.now() > end) throw new Error('timed out: ' + what);
    await sleep(200);
  }
};
let failures = 0;
const step = (ok, what) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
  if (!ok) ++failures;
};
// What the document printed last: the keys held and the gamepad's readings.
const held = async () => {
  const lines = JSON.parse(await evaluate('JSON.stringify(window.__out)'))
                    .map(l => l.replace(/^"(.*)"$/, '$1').replace(/\\"/g, '"'))
                    .filter(l => l.startsWith('in='));
  return lines.length ? lines.at(-1).slice(3) : '';
};
const becomes = async (want, what, ms = 15000) => {
  let got = '';
  const ok = await until(what, async () => (got = await held()) === want, ms).catch(() => false);
  step(ok, `${what}: ${got}${ok ? '' : `, not ${want}`}`);
};
const W = {key: 'w', code: 'KeyW', windowsVirtualKeyCode: 87, nativeVirtualKeyCode: 87};
const press = () => page.send('Input.dispatchKeyEvent', {type: 'rawKeyDown', ...W});
const release = () => page.send('Input.dispatchKeyEvent', {type: 'keyUp', ...W});
const PUSHED = '{"A":1,"LeftX":-0.5}';

try {
  await page.send('Page.navigate', {url: `${ORIGIN}/pad/?src=main.ari`});
  await until('the page runs its document', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  await sleep(1500);
  // A click on the main view, clear of the window: the keyboard is the document's.
  for (const type of ['mouseMoved', 'mousePressed', 'mouseReleased'])
    await page.send('Input.dispatchMouseEvent', {
      type, x: 700, y: 500, clickCount: type === 'mouseMoved' ? 0 : 1,
      button: type === 'mouseMoved' ? 'none' : 'left', buttons: type === 'mousePressed' ? 1 : 0});
  await sleep(300);
  await press();
  await until('W reaches the document', async () => (await held()).startsWith('["W"]'), 15000)
      .catch(() => null);
  await release();

  // 1. The gamepad: the south button and the left stick half way left, then the d-pad.
  await evaluate('__pad([-0.5, 0, 0, 0], [0])');
  await becomes(`[] ${PUSHED}`, 'a button and the stick are the document\'s');
  await evaluate('__pad([0, 0, 0, 0], [14])');
  await becomes('[] {"DPadLeft":1}', 'and follow the gamepad');
  await evaluate('__pad([-0.5, 0, 0, 0], [0])');
  await becomes(`[] ${PUSHED}`, 'the stick again');

  // 2. A key with it.
  await press();
  await becomes(`["W"] ${PUSHED}`, 'W held with it');

  // 3. The window's focus, as the browser reports it, both still held.
  await evaluate('window.dispatchEvent(new FocusEvent("blur")), 0');
  await becomes('[] {}', 'the window lost the focus: both let go');
  await sleep(1000);
  await becomes('[] {}', 'and stay so');
  await evaluate('window.dispatchEvent(new FocusEvent("focus")), 0');
  await becomes(`[] ${PUSHED}`, 'the focus back: the stick is, W is not until pressed again');
  await release();

  // 4. Behind another tab.
  await press();
  await becomes(`["W"] ${PUSHED}`, 'W held again');
  const other = await browser.send('Target.createTarget', {url: 'about:blank'});
  if (other.error) throw new Error('createTarget: ' + JSON.stringify(other.error));
  await browser.send('Target.activateTarget', {targetId: other.result.targetId});
  await until('the page is hidden', async () =>
    (await evaluate('document.visibilityState')) === 'hidden', 15000);
  await becomes('[] {}', 'hidden behind another tab: both let go');
  await browser.send('Target.activateTarget', {targetId: target.id});
  await page.send('Page.bringToFront');
  await until('the page is shown', async () =>
    (await evaluate('document.visibilityState')) === 'visible', 15000);
  await becomes(`[] ${PUSHED}`, 'in front again: the stick is back');
  await release();

  // 5. Loaded behind the other tab, the stick held from the start.
  await browser.send('Target.activateTarget', {targetId: other.result.targetId});
  await until('the page is hidden again', async () =>
    (await evaluate('document.visibilityState')) === 'hidden', 15000);
  await page.send('Page.navigate', {url: `${ORIGIN}/pad/?src=main.ari&again`});
  await until('the page runs its document behind the other tab', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  const drawsHidden = Number(await evaluate('window.__draws'));
  step(drawsHidden > 0, `hidden, it drew its document's first frame: ${drawsHidden} WebGL ` +
                        'draw(s) and clear(s)');
  await evaluate('__pad([-0.5, 0, 0, 0], [0])');
  await sleep(4000); // a hidden tab's timers come about once a second
  const drawnSince = Number(await evaluate('window.__draws')) - drawsHidden;
  step(drawnSince === 0, `and none since, still hidden: ${drawnSince} in 4 s`);
  const unseen = await held();
  step(unseen !== '' && !unseen.includes('LeftX'),
       `a page that never had the focus reads no gamepad: ${unseen}`);
  await browser.send('Target.activateTarget', {targetId: target.id});
  await page.send('Page.bringToFront');
  let first = '';
  const got = await until('the stick is read once the page is in front', async () =>
    (first = await held()).endsWith(PUSHED), 15000).catch(() => false);
  step(got, `the stick is read once the page is in front: ${first}`);

  // 6. In sight without the focus, then covered and uncovered.
  const quiet = async what => {
    await sleep(1500);
    const now = await held();
    step(now !== '' && !now.includes('LeftX'), `${what}: ${now}`);
  };
  await page.send('Page.navigate', {url: `${ORIGIN}/pad/?src=main.ari&unfocused`});
  await until('the page runs its document without the focus', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  await evaluate('__pad([-0.5, 0, 0, 0], [0])');
  await quiet('a page in sight without the focus reads no gamepad');
  await browser.send('Target.activateTarget', {targetId: other.result.targetId});
  await until('the unfocused page is hidden', async () =>
    (await evaluate('document.visibilityState')) === 'hidden', 15000);
  await browser.send('Target.activateTarget', {targetId: target.id});
  await page.send('Page.bringToFront');
  await until('the unfocused page is shown', async () =>
    (await evaluate('document.visibilityState')) === 'visible', 15000);
  await quiet('nor once it is uncovered');
  await evaluate('window.__focused = true, 0');
  const then = await until('the stick is read once the page has the focus', async () =>
    (first = await held()).endsWith(PUSHED), 15000).catch(() => false);
  step(then, `the stick is read once the page has the focus: ${first}`);
} catch (e) {
  step(false, e.message);
}

page.ws.close();
browser.ws.close();
await stopChildren(); // Chrome writes its profile until it has gone
server.close();
console.log(failures ? `FAILED (${failures})` : 'passed');
process.exit(failures ? 1 : 0);

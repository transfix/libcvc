// arigl_web_appearance.mjs — the look in arigl-web's page (docs/roadmap/ARIADNE_THEMES.md 5.3,
// TH3), in a real (headless) Chrome:
//
//   node arigl_web_appearance.mjs --web <share/arigl-web> --chrome <chrome> [--isolated]
//
// It serves the package with a document of its own on 127.0.0.1: slate, in the system's mode
// (appearance: mode: system). DevTools tells the page the system is dark, then light, then dark
// (Emulation.setEmulatedMedia, prefers-color-scheme), and:
//
//   1. the page's variables are slate dark's (--bg its background, --fg its text, --accent its
//      accent, --line its border, --dim muted, --bad error), not the page's own, and its
//      color-scheme is dark;
//   2. told the system is light, the look's variant follows: the variables are slate light's and
//      the color-scheme light;
//   3. and back to dark.
//
// Exit status 0 when every step passes.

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
  console.error('usage: arigl_web_appearance.mjs --web DIR --chrome PATH [--isolated]');
  process.exit(2);
}
const TIMEOUT_MS = Number(process.env.ARIGL_WEB_SMOKE_TIMEOUT_MS || 180000);

// slate's roles (src/cvc/ariadne/themes/slate.ari), each variant's.
const SLATE = {
  dark: {'--bg': '#0f1419', '--fg': '#d9e1ea', '--accent': '#6aaef0'},
  light: {'--bg': '#dfe5ec', '--fg': '#1c2530', '--accent': '#2563a8'},
};
const VARS = ['--bg', '--fg', '--dim', '--line', '--accent', '--bad'];

// The document: slate in the system's mode, a window to draw.
const DOC = `meta:
  name: page_look
appearance:
  theme: slate
  mode: system
windows:
  - window: Look
    pos: [40, 40]
    size: [360, 160]
    children:
      - text: the page follows the look
`;
const TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
               '.wasm': 'application/wasm', '.json': 'application/json'};
const ISOLATION = ISOLATED ? {'Cross-Origin-Opener-Policy': 'same-origin',
                              'Cross-Origin-Embedder-Policy': 'require-corp',
                              'Cross-Origin-Resource-Policy': 'same-origin'} : {};
const server = http.createServer((req, res) => {
  const p = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  if (p === '/look/main.ari') {
    res.writeHead(200, {'Content-Type': 'text/plain', 'Cache-Control': 'no-cache', ...ISOLATION});
    res.end(DOC);
    return;
  }
  const name = p === '/look/' ? 'index.html' : p.startsWith('/look/') ? p.slice(6) : null;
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

const profile = tempDir('arigl-web-appearance-'); // removed at exit, however the test ends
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
await page.send('Page.bringToFront');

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

// The system's mode, as the page's prefers-color-scheme has it.
const system = async mode => {
  const m = await page.send('Emulation.setEmulatedMedia',
                            {features: [{name: 'prefers-color-scheme', value: mode}]});
  if (m.error) throw new Error('setEmulatedMedia: ' + JSON.stringify(m.error));
};
// The page's variables and color-scheme, as the page's style computes them.
const look = () => evaluate(`(() => {
  const cs = getComputedStyle(document.documentElement);
  const out = {scheme: cs.colorScheme};
  for (const v of ${JSON.stringify(VARS)}) out[v] = cs.getPropertyValue(v).trim().toLowerCase();
  return JSON.stringify(out);
})()`).then(s => JSON.parse(s));
const shows = async variant => {
  const want = SLATE[variant];
  try {
    return await until(`the page shows slate ${variant}`, async () => {
      const l = await look();
      return l.scheme === variant && Object.keys(want).every(k => l[k] === want[k]) ? l : null;
    }, 20000);
  } catch (e) {
    return look().then(l => ({failed: true, ...l}));
  }
};

try {
  await system('dark');
  await page.send('Page.navigate', {url: `${ORIGIN}/look/?src=main.ari`});
  await until('the page runs its document', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');

  // 1. slate dark, the page's own variables gone.
  let l = await shows('dark');
  step(!l.failed, `the page's variables are slate dark's: ${JSON.stringify(l)}`);
  step(VARS.every(v => /^#[0-9a-f]{6}([0-9a-f]{2})?$/.test(l[v] || '')),
       `every variable is the look's colour: ${VARS.map(v => l[v]).join(' ')}`);

  // 2. The system turns light: the look's variant follows.
  await system('light');
  l = await shows('light');
  step(!l.failed, `told the system is light, the page is slate light: ${JSON.stringify(l)}`);

  // 3. And dark again.
  await system('dark');
  l = await shows('dark');
  step(!l.failed, `and dark again: ${JSON.stringify(l)}`);
} catch (e) {
  step(false, e.message);
}

page.ws.close();
browser.ws.close();
await stopChildren(); // Chrome writes its profile until it has gone
server.close();
console.log(failures ? `${failures} step(s) failed` : 'all steps passed');
process.exit(failures ? 1 : 0);

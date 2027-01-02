// arigl_web_canvas.mjs — a canvas (docs/roadmap/ARIADNE_CANVAS.md, CV4) in arigl-web, in a real
// (headless) Chrome, through the page's own input: arigl-web draws it with the same ImGui code as
// arigl, in WebGL2, and ari's terminal page draws it as cells.
//
//   node arigl_web_canvas.mjs --web <share/arigl-web> \
//        --docset <src/cvc/tests/data/ariadne_docset> --chrome <chrome or chromium> [--isolated]
//
// It serves the package on 127.0.0.1 with the document set's app/ beside it, and then:
//
//   1. /canvas/ runs app/canvas.ari: three shapes and a text on a canvas, its pick: and pointer:
//      keys watched through the page (ariadneWeb.watchUi). The pointer is moved over the canvas
//      at two places, and the point canvas.hover reports at each (canvas units, one a document px)
//      places the canvas's box on the page and gives the UI's scale. A screenshot must then have
//      the red rect, the green circle and the blue triangle where the document puts them, and the
//      background between them. A click on the green circle must name it (canvas.picked, which
//      the text under the canvas shows, and the line the document prints), a click on the red
//      rect must name that, and a click on the canvas's empty part none.
//   2. /sprites/ runs app/canvas_sprites.ari, its sheet (canvas_sheet.png) preloaded: 2000 sprites
//      moved every tick. Its sheet's colours must show, and the frames arigl draws in 5 s are
//      counted (ariadneWeb.ui.frame) and printed as a frame time beside canvas.ari's, which CV4's
//      As built note records. Times are printed, never asserted (13.4).
//   3. When the package has ari's terminal page (ari.html), canvas.ari there: the terminal must
//      show the canvas's text, and the line under it.
//   4. And app/chart_titles.ari there: a chart and a plot per host under repeat:, each titled with
//      an expression (docs/ARIADNE.md §4). The terminal must show each host's name as its chart's
//      title and its name and "tx" as its plot's, and no expression's text.
//   5. And app/chart_window.ari, the page run with --graphics mono (/mono/, its config's flags): a
//      chart with an x window (x_span:) is the text chart, and its heading the window's range; the
//      overview above it (a range selector on the same x_view) is that range of the data's.
//
// --isolated serves the pages cross-origin isolated, for a threaded (wasm-mt) package. Exit status
// 0 when every step passes.

import {spawn} from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import path from 'node:path';
import zlib from 'node:zlib';
import {child, stopChildren, tempDir} from './tmp_dirs.mjs';

const argv = process.argv.slice(2);
const opt = name => {
  const i = argv.indexOf(name);
  return i >= 0 ? argv[i + 1] : undefined;
};
const WEB = opt('--web'), DOCSET = opt('--docset'), CHROME = opt('--chrome');
const ISOLATED = argv.includes('--isolated');
if (!WEB || !DOCSET || !CHROME) {
  console.error('usage: arigl_web_canvas.mjs --web DIR --docset DIR --chrome PATH [--isolated]');
  process.exit(2);
}
const TIMEOUT_MS = Number(process.env.ARIGL_WEB_SMOKE_TIMEOUT_MS || 180000);
const APP = path.join(DOCSET, 'app');

// The shapes of canvas.ari, in its canvas's units (one a document px from the box's top left).
const SHAPES = {red: {at: [80, 65], colour: 'red'}, green: {at: [220, 65], colour: 'green'},
                blue: {at: [340, 90], colour: 'blue'}};
const EMPTY = [380, 160]; // no shape there: the canvas's background
const SPRITES_CONFIG = JSON.stringify({src: 'canvas_sprites.ari', preload: ['canvas_sheet.png']});
const MONO_CONFIG = JSON.stringify({flags: ['--graphics', 'mono']}); // ari's page, step 5

const TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
               '.wasm': 'application/wasm', '.json': 'application/json', '.ari': 'text/plain',
               '.png': 'image/png'};
const ISOLATION = ISOLATED ? {'Cross-Origin-Opener-Policy': 'same-origin',
                              'Cross-Origin-Embedder-Policy': 'require-corp',
                              'Cross-Origin-Resource-Policy': 'same-origin'} : {};
// /canvas/<f>, /sprites/<f> and /mono/<f>: the package's file f, else the document set's app/f.
const server = http.createServer((req, res) => {
  const p = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  const m = /^\/(canvas|sprites|mono)\/(.*)$/.exec(p);
  const headers = {'Cache-Control': 'no-cache', ...ISOLATION};
  const missing = () => {
    res.writeHead(404, {'Content-Type': 'text/plain', ...headers});
    res.end('not found');
  };
  if (!m || m[2].includes('..')) return missing();
  const [, site, rest] = m;
  if ((site === 'sprites' || site === 'mono') && rest === 'ariadne.config.json') {
    res.writeHead(200, {'Content-Type': 'application/json', ...headers});
    return res.end(site === 'mono' ? MONO_CONFIG : SPRITES_CONFIG);
  }
  const name = rest === '' ? 'index.html' : rest;
  let f = path.join(WEB, name);
  if (!fs.existsSync(f) || !fs.statSync(f).isFile()) f = path.join(APP, name);
  if (!fs.existsSync(f) || !fs.statSync(f).isFile()) return missing();
  res.writeHead(200, {'Content-Type': TYPES[path.extname(f)] || 'application/octet-stream',
                      ...headers});
  fs.createReadStream(f).pipe(res);
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const ORIGIN = `http://127.0.0.1:${server.address().port}`;

const profile = tempDir('arigl-web-canvas-'); // removed at exit, however the test ends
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
const r = await fetch(`http://${devtools.host}/json/new?about:blank`, {method: 'PUT'});
const page = await connect((await r.json()).webSocketDebuggerUrl);
const evaluate = async expr => {
  const m = await page.send('Runtime.evaluate', {expression: expr, returnByValue: true,
                                                 awaitPromise: true});
  if (m.result && m.result.exceptionDetails)
    throw new Error(expr.slice(0, 200) + ': ' + JSON.stringify(m.result.exceptionDetails));
  return m.result && m.result.result ? m.result.result.value : undefined;
};
await page.send('Page.enable');
await page.send('Page.bringToFront');
await page.send('Page.addScriptToEvaluateOnNewDocument', {source: `(() => {
window.__out = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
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

// The page's input, in CSS px over the page (the canvas fills it).
const mouse = (type, x, y, button = 'none', clickCount = 0) =>
  page.send('Input.dispatchMouseEvent', {type, x, y, button, clickCount,
                                         buttons: button === 'left' ? 1 : 0});
const move = async (x, y) => { await mouse('mouseMoved', x, y); await sleep(150); };
const click = async (x, y) => {
  await move(x, y);
  await mouse('mousePressed', x, y, 'left', 1);
  await sleep(80);
  await mouse('mouseReleased', x, y, 'left', 1);
  await sleep(300);
};
// What the document printed, each line as the string it printed ((print S) quotes a string).
const printed = () => evaluate('JSON.stringify(window.__out)')
                          .then(s => JSON.parse(s).map(l => l.replace(/^"(.*)"$/, '$1')));
// The UI's last report (ariadneWeb.watchUi): {frame, display, state: {key: value}}.
const ui = () => evaluate('JSON.stringify(window.ariadneWeb && ariadneWeb.ui || null)')
                     .then(s => JSON.parse(s || 'null'));
const keyNow = async k => ((await ui()) || {state: {}}).state[k];
// The report of a frame drawn after now, so a key read there is the frame's after an input.
const nextUi = async () => {
  const f0 = ((await ui()) || {frame: -1}).frame;
  return until('a frame after the input', async () => {
    const u = await ui();
    return u && u.frame > f0 + 1 ? u : null;
  }, 10000);
};

// A PNG screenshot's pixels (8-bit RGB or RGBA, not interlaced: what Chrome writes), as RGBA.
function pngPixels(buf) {
  let at = 8, w = 0, h = 0, channels = 0;
  const idat = [];
  while (at < buf.length) {
    const len = buf.readUInt32BE(at), type = buf.toString('ascii', at + 4, at + 8);
    const data = buf.subarray(at + 8, at + 8 + len);
    if (type === 'IHDR') {
      w = data.readUInt32BE(0);
      h = data.readUInt32BE(4);
      if (data[8] !== 8 || data[12] !== 0) throw new Error('not an 8-bit, non-interlaced PNG');
      channels = {2: 3, 6: 4}[data[9]];
      if (!channels) throw new Error('PNG colour type ' + data[9]);
    } else if (type === 'IDAT') {
      idat.push(data);
    } else if (type === 'IEND') {
      break;
    }
    at += 12 + len;
  }
  const raw = zlib.inflateSync(Buffer.concat(idat));
  const stride = w * channels, out = Buffer.alloc(w * h * 4);
  let prev = Buffer.alloc(stride);
  for (let y = 0; y < h; ++y) {
    const filter = raw[y * (stride + 1)];
    const line = Buffer.from(raw.subarray(y * (stride + 1) + 1, (y + 1) * (stride + 1)));
    for (let x = 0; x < stride; ++x) {
      const a = x >= channels ? line[x - channels] : 0, b = prev[x];
      const c = x >= channels ? prev[x - channels] : 0;
      let v = line[x];
      if (filter === 1) v += a;
      else if (filter === 2) v += b;
      else if (filter === 3) v += (a + b) >> 1;
      else if (filter === 4) {
        const p = a + b - c, pa = Math.abs(p - a), pb = Math.abs(p - b), pc = Math.abs(p - c);
        v += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
      }
      line[x] = v & 255;
    }
    for (let x = 0; x < w; ++x)
      for (let k = 0; k < 4; ++k)
        out[(y * w + x) * 4 + k] = k < channels ? line[x * channels + k] : 255;
    prev = line;
  }
  return {w, h, px: out};
}
const screenshot = async () => pngPixels(Buffer.from(
    (await page.send('Page.captureScreenshot', {format: 'png'})).result.data, 'base64'));
const COLOURS = {
  red: (r, g, b) => r > 190 && g < 90 && b < 90,
  green: (r, g, b) => g > 160 && r < 90 && b < 120,
  blue: (r, g, b) => b > 190 && r < 90 && g < 130,
  yellow: (r, g, b) => r > 190 && g > 160 && b < 90,
  cyan: (r, g, b) => g > 150 && b > 170 && r < 90,
  background: (r, g, b) => r < 40 && g < 40 && b < 50, // #11151c
};
const rgbAt = (shot, x, y) => {
  const i = (Math.round(y) * shot.w + Math.round(x)) * 4;
  return [shot.px[i], shot.px[i + 1], shot.px[i + 2]];
};
// How many pixels of a colour lie in [x0, x1) x [y0, y1).
const count = (shot, [x0, y0, x1, y1], colour) => {
  let n = 0;
  for (let y = Math.max(0, y0); y < Math.min(shot.h, y1); ++y)
    for (let x = Math.max(0, x0); x < Math.min(shot.w, x1); ++x) {
      const i = (y * shot.w + x) * 4;
      if (COLOURS[colour](shot.px[i], shot.px[i + 1], shot.px[i + 2])) ++n;
    }
  return n;
};

// The frames arigl draws in `ms`, by its report's frame number: a frame time in ms.
const frameTime = async ms => {
  const a = await ui(), t0 = Date.now();
  await sleep(ms);
  const b = await ui(), dt = Date.now() - t0;
  const frames = b && a ? b.frame - a.frame : 0;
  return {frames, ms: frames > 0 ? dt / frames : Infinity};
};

const WATCH = ['canvas.picked', 'canvas.hover', 'canvas.hover.x', 'canvas.hover.y'];
let baseline = null;
try {
  // 1. canvas.ari in arigl-web.
  await page.send('Page.navigate', {url: `${ORIGIN}/canvas/?src=canvas.ari`});
  await until('the page runs canvas.ari', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  await evaluate(`ariadneWeb.watchUi(${JSON.stringify(WATCH)})`);
  await until('the UI reports', ui, 30000);
  await sleep(1000);
  // The box: the pointer at two places over the window's middle, each read back in canvas units.
  const probe = async (x, y) => {
    await move(x, y);
    const u = await nextUi();
    const hx = Number(u.state['canvas.hover.x']), hy = Number(u.state['canvas.hover.y']);
    return u.state['canvas.hover.x'] ? [hx, hy] : null;
  };
  let p1 = null, p2 = null, at = null;
  for (const [x, y] of [[150, 150], [200, 170], [120, 130], [250, 200]]) {
    p1 = await probe(x, y);
    if (!p1) continue;
    p2 = await probe(x + 60, y + 30);
    if (p2) { at = [x, y]; break; }
  }
  step(!!(p1 && p2), `the pointer over the canvas is reported in its units: ${JSON.stringify(p1)}` +
                     ` and ${JSON.stringify(p2)}`);
  if (!p1 || !p2) throw new Error('the canvas was not found on the page');
  const scale = 60 / (p2[0] - p1[0]);
  const ox = at[0] - p1[0] * scale, oy = at[1] - p1[1] * scale;
  const page_xy = ([cx, cy]) => [ox + cx * scale, oy + cy * scale];
  console.log(`     the box's top left at (${ox.toFixed(1)}, ${oy.toFixed(1)}) CSS px, ` +
              `${scale.toFixed(3)} px a unit`);
  await move(5, 700); // off the canvas, so nothing is hovered in the shot
  await sleep(500);
  const shot = await screenshot();
  const dpr = shot.w / (await evaluate('window.innerWidth'));
  for (const [name, s] of Object.entries(SHAPES)) {
    const [x, y] = page_xy(s.at);
    const rgb = rgbAt(shot, x * dpr, y * dpr);
    step(COLOURS[s.colour](...rgb), `the ${name} shape is drawn where the document puts it: ` +
                                    `${JSON.stringify(rgb)} at (${x.toFixed(0)}, ${y.toFixed(0)})`);
  }
  {
    const [x, y] = page_xy(EMPTY);
    const rgb = rgbAt(shot, x * dpr, y * dpr);
    step(COLOURS.background(...rgb),
         `the canvas's background between them: ${JSON.stringify(rgb)}`);
  }
  // Picks: the green circle, the red rect, then the canvas's empty part.
  const picks = [['green', page_xy(SHAPES.green.at)], ['red', page_xy(SHAPES.red.at)],
                 ['', page_xy(EMPTY)]];
  for (const [want, [x, y]] of picks) {
    await click(x, y);
    const got = await until(`the pick of ${want || 'nothing'}`, async () => {
      const v = await keyNow('canvas.picked');
      return v === want ? 'ok' : null;
    }, 10000).catch(async () =>
        `canvas.picked is ${JSON.stringify(await keyNow('canvas.picked'))}`);
    const said = await until('the printed line', async () =>
      (await printed()).includes(`canvas: picked ${want}`) ? 'ok' : null, 10000)
                     .catch(async () => JSON.stringify((await printed()).slice(-3)));
    step(got === 'ok' && said === 'ok',
         `a click ${want ? 'on the ' + want + ' shape names it' : 'on no shape names none'}` +
         ` (the text under the canvas: "picked: ${want}"): ${got}, printed ${said}`);
  }
  baseline = await frameTime(3000);

  // 2. 2000 sprites moving, their sheet preloaded.
  await page.send('Page.navigate', {url: `${ORIGIN}/sprites/`});
  await until('the page runs canvas_sprites.ari', async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  await evaluate(`ariadneWeb.watchUi(${JSON.stringify(['swarm.shapes.bugs.at'])})`);
  await until('the sprites move', async () => {
    const a = await keyNow('swarm.shapes.bugs.at');
    await sleep(300);
    const b = await keyNow('swarm.shapes.bugs.at');
    return a && b && a !== b;
  }, 60000);
  await sleep(2000);
  const sprites = await frameTime(5000);
  const sshot = await screenshot();
  const box = [0, 0, sshot.w, sshot.h];
  const seen = ['red', 'yellow', 'green', 'cyan'].map(c => [c, count(sshot, box, c)]);
  step(seen.every(([, n]) => n > 200),
       `the sheet's four cells show: ${seen.map(([c, n]) => `${c} ${n}`).join(', ')}`);
  step(sprites.frames > 0, `2000 sprites: ${sprites.frames} frames in 5 s, ` +
                           `${sprites.ms.toFixed(2)} ms a frame (canvas.ari's: ` +
                           `${baseline.frames} frames in 3 s, ${baseline.ms.toFixed(2)} ms)`);
  await evaluate('ariadneWeb.watchUi(null)');

  // 3. ari's terminal page: the canvas's text, and the line under it.
  if (fs.existsSync(path.join(WEB, 'ari.html'))) {
    await page.send('Page.navigate', {url: `${ORIGIN}/canvas/ari.html?src=canvas.ari`});
    const shown = await until('ari\'s page shows the canvas', async () =>
      (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running' &&
      /Pick a shape/.test(await evaluate('ariadneWeb.text()')) &&
      /picked:/.test(await evaluate('ariadneWeb.text()')), 60000).catch(() => false);
    step(shown, 'ari\'s page shows the canvas\'s text in its cells, and the line under it' +
                (shown ? '' : ': ' + JSON.stringify((await evaluate('ariadneWeb.text()')) || '')
                                       .slice(0, 400)));

    // 4. chart_titles.ari: each host's chart and plot titled with its name, computed.
    await page.send('Page.navigate', {url: `${ORIGIN}/canvas/ari.html?src=chart_titles.ari`});
    const text = async () => (await evaluate('window.ariadneWeb && ariadneWeb.text()')) || '';
    const titled = t => ['web01', 'web02'].every(h => new RegExp(`${h}(?! tx)`).test(t) &&
                                                       t.includes(`${h} tx`)) &&
                        !t.includes('state-get');
    const computed = await until('ari\'s page shows each host\'s titles', async () =>
      (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running' &&
      titled(await text()), 60000).catch(() => false);
    step(computed, 'ari\'s page titles each host\'s chart and plot with its name, computed' +
                   (computed ? '' : ': ' + JSON.stringify(await text()).slice(0, 600)));

    // 5. chart_window.ari in mono: the text chart's heading is the x window's range.
    await page.send('Page.navigate', {url: `${ORIGIN}/mono/ari.html?src=chart_window.ari`});
    const ranged = await until('ari\'s page shows the window\'s range', async () =>
      (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running' &&
      (await text()).includes('Requests (14:30..15:00 UTC)') &&
      (await text()).includes('Overview: 14:30..15:00 UTC of 14:00..15:00 UTC'), 60000)
      .catch(() => false);
    step(ranged, 'ari\'s page heads a windowed chart and its overview with the window\'s range' +
                 (ranged ? '' : ': ' + JSON.stringify(await text()).slice(0, 600)));
  }
} catch (e) {
  step(false, e.message);
}

page.ws.close();
await stopChildren(); // Chrome writes its profile until it has gone
server.close();
console.log(failures ? `FAILED (${failures})` : 'passed');
process.exit(failures ? 1 : 0);

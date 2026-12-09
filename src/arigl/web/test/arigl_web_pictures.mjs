// arigl_web_pictures.mjs — arigl-web's pictures (docs/roadmap/ARIADNE_MEDIA.md §2) decoded by the
// page, in a real (headless) Chrome: the media cache hands a still picture's bytes to
// cvc-image-worker.js, beside arigl.js, where createImageBitmap decodes them off the page's thread
// and the pixels come back to the module; an animated GIF stays with stb, which keeps its frames.
// A page without the worker file decodes every picture with stb, as before.
//
//   node arigl_web_pictures.mjs --web <share/arigl-web> --chrome <chrome or chromium> [--isolated]
//
// It serves the package on 127.0.0.1 under a strict Content-Security-Policy (no inline code, no
// blob: worker), with a document of its own: four pictures, each in a window at a known place,
// and an on_tick that prints their statuses as they change. The pictures are made by the same
// Chrome first (OffscreenCanvas.convertToBlob), each a few flat colours to find on the screen:
//
//   photo.jpg   3000x2250, red, green, blue and yellow quarters: downscaled to 2048 by the browser
//   turned.jpg  300x200, the same quarters, with an EXIF orientation of 6 (turned a quarter right)
//   alpha.png   64x64, its left half magenta, its right half transparent
//   anim.gif    src/ari/tests/media/anim.gif, 4 frames
//
// Then, at /pics/ (the package as it is), every picture must be ready; the page must have decoded
// the three still ones (Module.cvcImages.decoded) and not the GIF; on a screenshot, the photo's
// quarters must be where they are in the file, the turned photo's turned and upright (taller than
// wide, not stretched), and the PNG's transparent half not drawn. At /bare/ (the same files, but
// no cvc-image-worker.js) every picture must be ready too, decoded by stb (the worker gone,
// Module.cvcImages.dead), the photo's quarters in place and the turned photo as stored (stb reads
// no EXIF). No case may report a CSP violation. Exit status 0 when every step passes.

import {spawn} from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import zlib from 'node:zlib';

const argv = process.argv.slice(2);
const opt = name => {
  const i = argv.indexOf(name);
  return i >= 0 ? argv[i + 1] : undefined;
};
const WEB = opt('--web'), CHROME = opt('--chrome');
const ISOLATED = argv.includes('--isolated');
if (!WEB || !CHROME) {
  console.error('usage: arigl_web_pictures.mjs --web DIR --chrome PATH [--isolated]');
  process.exit(2);
}
const TIMEOUT_MS = Number(process.env.ARIGL_WEB_SMOKE_TIMEOUT_MS || 180000);
const HERE = path.dirname(fileURLToPath(import.meta.url));
const GIF = fs.readFileSync(path.resolve(HERE, '../../../ari/tests/media/anim.gif'));

// Each window's place on the page (CSS px), as the document puts it.
const WIN = {photo: [20, 20, 300, 260], turned: [340, 20, 200, 300], alpha: [560, 20, 180, 200],
             anim: [560, 260, 120, 100]};
const doc = origin => `meta:
  name: pictures
  min_libcvc: 4.0.0
init: (state-set "pics.said" "")
on_tick: |
  (begin
    (state-set "pics.now" (str-concat "pictures: photo " (state-get "pics.photo")
                                      ", turned " (state-get "pics.turned")
                                      ", alpha " (state-get "pics.alpha")
                                      ", anim " (state-get "pics.anim")))
    (if (!= (state-get "pics.now") (state-get "pics.said"))
        (begin
          (state-set "pics.said" (state-get "pics.now"))
          (print (state-get "pics.now")))))
windows:
  - window: Photo
    pos: [${WIN.photo[0]}, ${WIN.photo[1]}]
    size: [${WIN.photo[2]}, ${WIN.photo[3]}]
    children:
      - image: photo
        src: ${origin}/media/photo.jpg
        size: [240, 180]
        fit: fill
        status: pics.photo
  - window: Turned
    pos: [${WIN.turned[0]}, ${WIN.turned[1]}]
    size: [${WIN.turned[2]}, ${WIN.turned[3]}]
    children:
      - image: turned
        src: ${origin}/media/turned.jpg
        size: 120
        status: pics.turned
  - window: Alpha
    pos: [${WIN.alpha[0]}, ${WIN.alpha[1]}]
    size: [${WIN.alpha[2]}, ${WIN.alpha[3]}]
    children:
      - image: alpha
        src: ${origin}/media/alpha.png
        size: [120, 120]
        status: pics.alpha
  - window: Anim
    pos: [${WIN.anim[0]}, ${WIN.anim[1]}]
    size: [${WIN.anim[2]}, ${WIN.anim[3]}]
    children:
      - image: anim
        src: ${origin}/media/anim.gif
        size: [24, 24]
        status: pics.anim
`;

const CSP = "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self'; " +
            "connect-src 'self'; img-src 'self' data: blob:";
const TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
               '.wasm': 'application/wasm', '.json': 'application/json'};
const ISOLATION = ISOLATED ? {'Cross-Origin-Opener-Policy': 'same-origin',
                              'Cross-Origin-Embedder-Policy': 'require-corp',
                              'Cross-Origin-Resource-Policy': 'same-origin'} : {};
const MEDIA = {}; // name -> bytes, made below
let ORIGIN = '';
const server = http.createServer((req, res) => {
  const p = decodeURIComponent(new URL(req.url, 'http://x').pathname);
  const m = /^\/(pics|bare)(\/.*)$/.exec(p);
  const headers = {'Cache-Control': 'no-cache', 'Content-Security-Policy': CSP, ...ISOLATION};
  const send = (type, body) => {
    res.writeHead(200, {'Content-Type': type, ...headers});
    res.end(body);
  };
  const missing = () => {
    res.writeHead(404, {'Content-Type': 'text/plain', ...headers});
    res.end('not found');
  };
  if (!m) return missing();
  const [, site, rest] = m;
  if (rest === '/main.ari') return send('text/plain', doc(`${ORIGIN}/${site}`));
  if (rest === '/ariadne.config.json')
    return send('application/json', JSON.stringify({flags: ['--net-allow', '{origin}']}));
  if (rest.startsWith('/media/') && MEDIA[rest.slice(7)])
    return send('application/octet-stream', MEDIA[rest.slice(7)]); // as an upload is served
  if (site === 'bare' && rest === '/cvc-image-worker.js') return missing();
  const name = rest === '/' ? 'index.html' : rest.slice(1);
  const f = !name.includes('..') ? path.join(WEB, name) : null;
  if (!f || !fs.existsSync(f) || !fs.statSync(f).isFile()) return missing();
  res.writeHead(200, {'Content-Type': TYPES[path.extname(f)] || 'application/octet-stream',
                      ...headers});
  fs.createReadStream(f).pipe(res);
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
ORIGIN = `http://127.0.0.1:${server.address().port}`;

const profile = fs.mkdtempSync(path.join(os.tmpdir(), 'arigl-web-pictures-'));
const chrome = spawn(CHROME, [
  '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
  '--no-first-run', '--no-default-browser-check', '--no-sandbox',
  '--enable-unsafe-swiftshader', '--use-angle=swiftshader', '--ignore-gpu-blocklist',
  // Chrome 158-159's renderer SIGSEGV on a JSPI stack: see arigl_web_smoke.mjs's startChrome.
  '--enable-features=StackScanMaxFramePointerToStackEndGap',
  '--window-size=1024,768', 'about:blank'], {stdio: ['ignore', 'ignore', 'pipe']});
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

// The pictures, made in this Chrome (about:blank, before any page): base64 of each file.
const made = await evaluate(`(async () => {
  const quarters = (g, w, h) => {
    for (const [c, x, y] of [['#f00', 0, 0], ['#0f0', 1, 0], ['#00f', 0, 1], ['#ff0', 1, 1]]) {
      g.fillStyle = c;
      g.fillRect(x * w / 2, y * h / 2, w / 2, h / 2);
    }
  };
  const make = async (w, h, draw, type) => {
    const c = new OffscreenCanvas(w, h);
    draw(c.getContext('2d'), w, h);
    const u = new Uint8Array(await (await c.convertToBlob({type, quality: 0.92})).arrayBuffer());
    let s = '';
    for (let i = 0; i < u.length; i += 0x8000) s += String.fromCharCode(...u.subarray(i, i + 0x8000));
    return btoa(s);
  };
  return {photo: await make(3000, 2250, quarters, 'image/jpeg'),
          turned: await make(300, 200, quarters, 'image/jpeg'),
          alpha: await make(64, 64, (g, w, h) => { g.fillStyle = '#f0f'; g.fillRect(0, 0, w / 2, h); },
                            'image/png')};
})()`);
// turned.jpg: an APP1 Exif segment after the JPEG's SOI, whose IFD0 has one entry, Orientation
// (0x0112, SHORT) = 6.
const withOrientation = (jpeg, o) => {
  const tiff = [0x4d, 0x4d, 0, 0x2a, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, o, 0, 0,
                0, 0, 0, 0];
  const exif = [0x45, 0x78, 0x69, 0x66, 0, 0, ...tiff];
  const app1 = Buffer.from([0xff, 0xe1, (exif.length + 2) >> 8, (exif.length + 2) & 255, ...exif]);
  return Buffer.concat([jpeg.subarray(0, 2), app1, jpeg.subarray(2)]);
};
MEDIA['photo.jpg'] = Buffer.from(made.photo, 'base64');
MEDIA['turned.jpg'] = withOrientation(Buffer.from(made.turned, 'base64'), 6);
MEDIA['alpha.png'] = Buffer.from(made.alpha, 'base64');
MEDIA['anim.gif'] = GIF;

await page.send('Page.addScriptToEvaluateOnNewDocument', {source: `(() => {
window.__out = [];
window.__csp = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
document.addEventListener('securitypolicyviolation', e =>
  window.__csp.push(e.violatedDirective + ' ' + e.blockedURI));
})();`});

const sleep = ms => new Promise(r => setTimeout(r, ms));
const until = async (what, check, ms = TIMEOUT_MS) => {
  const end = Date.now() + ms;
  for (;;) {
    const v = await check();
    if (v) return v;
    if (Date.now() > end) throw new Error('timed out: ' + what);
    await sleep(250);
  }
};
let failures = 0;
const step = (ok, what) => {
  console.log(`${ok ? 'ok  ' : 'FAIL'} ${what}`);
  if (!ok) ++failures;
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

// The pixels of one flat colour inside a window's rectangle: how many, their centre and their box.
const COLOURS = {
  red: (r, g, b) => r > 200 && g < 80 && b < 80,
  green: (r, g, b) => g > 200 && r < 80 && b < 80,
  blue: (r, g, b) => b > 200 && r < 80 && g < 80,
  yellow: (r, g, b) => r > 200 && g > 200 && b < 80,
  magenta: (r, g, b) => r > 200 && b > 200 && g < 80,
};
function find(shot, [wx, wy, ww, wh], colour) {
  const is = COLOURS[colour];
  let n = 0, sx = 0, sy = 0, x0 = Infinity, y0 = Infinity, x1 = -1, y1 = -1;
  for (let y = wy; y < Math.min(shot.h, wy + wh); ++y)
    for (let x = wx; x < Math.min(shot.w, wx + ww); ++x) {
      const i = (y * shot.w + x) * 4;
      if (!is(shot.px[i], shot.px[i + 1], shot.px[i + 2])) continue;
      ++n; sx += x; sy += y;
      x0 = Math.min(x0, x); y0 = Math.min(y0, y); x1 = Math.max(x1, x); y1 = Math.max(y1, y);
    }
  return {n, x: n ? sx / n : 0, y: n ? sy / n : 0, w: x1 - x0 + 1, h: y1 - y0 + 1};
}
// The four quarters as [top-left, top-right, bottom-left, bottom-right], when each is there.
function quarters(shot, win) {
  const q = Object.fromEntries(['red', 'green', 'blue', 'yellow'].map(c => [c, find(shot, win, c)]));
  if (Object.values(q).some(f => f.n < 200)) return {q, order: null};
  const byPlace = Object.entries(q).sort((a, b) => a[1].y - b[1].y);
  const top = byPlace.slice(0, 2).sort((a, b) => a[1].x - b[1].x);
  const bottom = byPlace.slice(2).sort((a, b) => a[1].x - b[1].x);
  const all = Object.values(q);
  const box = {w: Math.max(...all.map(f => f.x)) - Math.min(...all.map(f => f.x)),
               h: Math.max(...all.map(f => f.y)) - Math.min(...all.map(f => f.y))};
  return {q, box, order: [...top, ...bottom].map(e => e[0]).join(' ')};
}

async function run(site, viaPage) {
  await page.send('Page.navigate', {url: `${ORIGIN}/${site}/?src=main.ari`});
  await until(`${site}: the page runs its document`, async () =>
    (await evaluate('window.ariadneWeb && ariadneWeb.state')) === 'running');
  const line = await until(`${site}: every picture settles`, async () => {
    const out = JSON.parse(await evaluate('JSON.stringify(window.__out)'));
    // print writes a string quoted.
    const last = out.map(l => (/pictures: [^"]*/.exec(l) || [''])[0]).filter(Boolean).pop();
    return last && !/loading|nil/.test(last) ? last : null;
  }).catch(async e => e.message + '; printed: ' +
                      await evaluate('JSON.stringify(window.__out.slice(-6))') + '; log: ' +
                      await evaluate('JSON.stringify([...ariadneWeb.log.slice(-6), ...ariadneWeb.warnings.slice(-4)])'));
  step(line === 'pictures: photo ready, turned ready, alpha ready, anim ready', `${site}: ${line}`);
  await sleep(1500); // a few frames with them
  const images = JSON.parse(await evaluate(
      'JSON.stringify(Module.cvcImages ? (({decoded, refused, fallback, dead, ready, error}) =>' +
      ' ({decoded, refused, fallback, dead, ready, error}))(Module.cvcImages) : null)'));
  if (viaPage)
    step(images && images.ready && !images.dead && images.decoded === 3 && images.refused === 0,
         `${site}: the page decoded the three still pictures, not the GIF: ${JSON.stringify(images)}`);
  else
    step(!images || (images.dead && images.decoded === 0),
         `${site}: without cvc-image-worker.js, stb decoded them all: ${JSON.stringify(images)}`);

  const shot = pngPixels(Buffer.from(
      (await page.send('Page.captureScreenshot', {format: 'png'})).result.data, 'base64'));
  const photo = quarters(shot, WIN.photo);
  step(photo.order === 'red green blue yellow',
       `${site}: the photo's quarters in place: ${photo.order} ${JSON.stringify(photo.box)}`);
  const turned = quarters(shot, WIN.turned);
  // Turned a quarter right: what was on the left is on top. 120 px wide, so 180 high upright.
  const want = viaPage ? 'blue red yellow green' : 'red green blue yellow';
  const upright = turned.box && (viaPage ? turned.box.h > turned.box.w * 1.2
                                         : turned.box.w > turned.box.h * 1.2);
  step(turned.order === want && upright,
       `${site}: the turned photo ${viaPage ? 'turned and upright' : 'as stored (stb reads no ' +
       'EXIF)'}: ${turned.order} ${JSON.stringify(turned.box)}`);
  const half = find(shot, WIN.alpha, 'magenta');
  step(half.n > 1000 && half.w / half.h > 0.4 && half.w / half.h < 0.6,
       `${site}: the PNG's transparent half is not drawn: magenta ${half.w}x${half.h}`);
  const csp = JSON.parse(await evaluate('JSON.stringify(window.__csp)'));
  step(csp.length === 0, `${site}: no CSP violation: ${JSON.stringify(csp)}`);
}

try {
  await run('pics', true);
  await run('bare', false);
} catch (e) {
  step(false, e.message);
}

page.ws.close();
const exited = new Promise(r => chrome.once('exit', r));
chrome.kill();
await Promise.race([exited, sleep(5000)]);
server.close();
if (!argv.includes('--keep'))
  try {
    fs.rmSync(profile, {recursive: true, force: true, maxRetries: 10, retryDelay: 300});
  } catch (e) {
    console.warn('could not remove ' + profile + ': ' + e.message);
  }
console.log(failures ? `FAILED (${failures})` : 'passed');
process.exit(failures ? 1 : 0);

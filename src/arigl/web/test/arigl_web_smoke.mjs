// arigl_web_smoke.mjs — arigl-web in a real (headless) Chrome: the shell loads a document set from
// its own origin, and refuses one from another origin or one that is not there. When the package
// has ari's terminal pages (ari.html, ari_tvision.html), the same document set must load there too,
// its text on the xterm.js screen. A document whose program fails while it runs must reach each
// page's warning hook (Module.ariadneWarning) and show there. A document that picks a file (the
// page's <input type=file>, handed a File by the test) must send it in chunks to the page's origin
// (/apps/up), every byte once, on both pages (docs/ARIADNE.md §10.8).
//
// The Ariadne shell (components/shell.ari) as the page's document, on a catalog of two small
// applications, must take clicks through its menus (ARIADNE_SHELL.md 4.9, SH19): Apps › Counter ›
// Add one must make Counter's count 1, and Windows › Count, in Counter's group, must raise its
// window. The page's pointer goes where arigl says it drew each menu title and item
// (ariadneWeb.watchUi: ImGuiBackend's menu probe, each frame).
//
// The same runs against ariglx-web (share/ariglx-web, the shell with an embedded Python): its page
// must run the same document set, and with --pydocs (src/arigl/web/test/python) a document's
// python: block with numpy and pycvc_gl, one with the stdlib's expat and SHA-2, a Python program
// in place of the document, and a block that raises must each do what they do natively, and in
// the full tier a VTK pipeline through
// vtkmodules too. When python312.zip has PIL (cvcpkg's pillow-cp312 for wasm), Pillow's codecs
// and FreeType must work in the page as well. Python's own report says how long the imports and a
// plain 200000-step loop took in the page, which this prints. With --wasmdocs (the ariglx_wasm_guests
// target's ariglx-wasm-guests: web/test/wasm's documents and the test guest, transformed for the
// browser), a document's wasm: block must run its guest in the page: the guest fetched with the
// document, its calls, pauses (a yield, and a loop of a few hundred gas slices) and a trap, and a
// guest over Chrome's 8 MB (big.wasm, the guest with a 9 MiB custom section after it, which this
// makes) compiled and instantiated asynchronously.
//
// A relay that goes silent without closing (its host gone, the path to it cut) must not hold the
// page's conference link for good: the page closes a link that has sent nothing for 10 s
// (state_transport::reap_idle) and dials again. Only arigl-web has a conference link (ariglx-web is
// built without the WebSocket transport), so the case runs there alone.
//
// A page in a background tab must keep its relay link (docs/ARIADNE.md §9.8.3), with --arisrv: once
// hidden it asks the relay for quiet (Ping.quiet_ms), its document keeps running when Chrome holds
// its timers to one wake a minute (run here after 10 s hidden, not 5 min), and with its main
// thread held for 13 s it neither closes its link nor dials again; shown, it ends its ask
// (quiet_ms 0). Hidden, it draws nothing (no WebGL draw or clear while its document ticks), and
// shown, it draws again. That a relay honours the ask is state_transport_ws_test's (CI's arisrv is
// the catalog's, which may not): this relay runs with --idle-timeout-s 60, so only the page is
// tested.
//
// The browser gate (docs/roadmap/WASM_JSPI_EXCEPTIONS.md, JX4): with WebAssembly.Suspending deleted
// before the page's own script runs, as in a browser without JSPI, each page must show the browsers
// it needs (Chrome 137, Firefox 153, Safari 27; iOS 27 on an iPhone or iPad, whatever the browser)
// in place of the load, and fetch neither the module's .js nor its .wasm. Every other case is the
// normal run, through the same gate.
//
//   node arigl_web_smoke.mjs --web <share/arigl-web> --docset <src/cvc/tests/data/ariadne_docset> \
//        --chrome <chrome or chromium> [--pydocs DIR [--expect-pil]] [--wasmdocs DIR]
//        [--isolated] [--shots DIR] [--keep]
//
// --expect-pil runs the Pillow case even when the zip has no PIL, so it fails instead of being
// skipped: pass it when the deps prefix had pillow-cp312's inittab manifest, which links PIL in.
// --shots writes each case's page as DIR/<n>.png, none for a page that gives no picture in 15 s
// (a blocked one). --isolated is for a threaded (wasm-mt) package: see below. With --pydocs as
// well, it adds ariglx's wasm-mt case, Python threads (threads.ari).
//
// It serves a site of its own on 127.0.0.1 (no other dependency: Node 22's http and WebSocket):
//
//   /apps/app/          the arigl-web files (index.html, arigl-web.js/.css, arigl.js/.wasm)
//   /apps/app/main.ari  the docset's app/, which imports lib/panel.ari and ../shared/note.ari
//   /apps/shared/       the docset's shared/
//   /apps/tiler/        the app again, with a page config that preloads the contour tiler's series
//                       from /apps/data/, the repository's examples/data
//   /apps/mol/          the app again, with a page config that preloads PDB entry 1GRL from there
//   /apps/flaky/        the app again, with a page config that preloads blob.bin, whose first
//                       download breaks off half-way (the page must fetch it again)
//   /apps/silent/       the app again, with a page config that makes it a conference client of
//                       /apps/silent-relay: a WebSocket "relay" that sends one empty frame, then
//                       nothing, and keeps the connection open
//   /apps/mounted/      with --arisrv: the app again, with a page config that runs
//                       src/arisrv/tests/mounted_apps_web.ari, two mounted applications with
//                       relays (transfix/libcvc#1683), on that arisrv (a stock relay, run here
//                       with mounted_apps_server.ari) through /apps/mounted-relay, a WebSocket
//                       passed through to it, so the page's CSP (connect-src 'self') holds
//   /apps/hidden/       with --arisrv: the app again, with a page config that runs hidden.ari (a
//                       relay: document that counts its ticks) on another arisrv through
//                       /apps/hidden-relay, which reads the page's frames as they pass
//   /apps/shell/        the arigl-web files again, with a page config that runs the repository's
//                       components/shell.ari on apps.json, a catalog of examples/ariadne/documents'
//                       Counter and JSON feed, served from there
//   /apps/py/           ariglx-web's files again, beside the --pydocs documents; /apps/pyprog/ the
//                       same with a page config that runs program.py and preloads program.ari
//   /apps/wasm/         ariglx-web's files again, beside the --wasmdocs documents and guests
//
// with an ordinary site's headers and a strict Content-Security-Policy (no inline code or style, no
// eval, nothing from another origin), so a pass also says both pages run under one. The
// single-threaded build needs no COOP/COEP, and none is sent. --isolated serves every response
// (files, configs and 404s) cross-origin isolated, as a threaded build's SharedArrayBuffer needs:
// Cross-Origin-Opener-Policy: same-origin, Cross-Origin-Embedder-Policy: require-corp and
// Cross-Origin-Resource-Policy: same-origin, and then every case must also find the page
// crossOriginIsolated, so one that fell back fails. The CSP stays: the module's workers are
// same-origin scripts. Chrome is driven over the DevTools protocol; each case reads
// window.ariadneWeb (the page's state, everything the runtime printed, and ari's terminal text)
// and fails on any CSP violation the page reports. A case whose page's renderer dies runs once
// more in a fresh Chrome (see the loop at the end). Exit status 0 when every case passes.

import {execFileSync, spawn} from 'node:child_process';
import crypto from 'node:crypto';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';
import {child, tempDir} from './tmp_dirs.mjs';

const argv = process.argv.slice(2);
const opt = name => {
  const i = argv.indexOf(name);
  return i >= 0 ? argv[i + 1] : undefined;
};
const WEB = opt('--web'), DOCSET = opt('--docset'), CHROME = opt('--chrome');
const SHOTS = opt('--shots'), PYDOCS = opt('--pydocs'), WASMDOCS = opt('--wasmdocs');
const ARISRV = opt('--arisrv'); // a relay for the mounted applications' case (any libcvc 4.x)
const EXPECT_PIL = argv.includes('--expect-pil');
const ISOLATED = argv.includes('--isolated');
if (!WEB || !DOCSET || !CHROME || (EXPECT_PIL && !PYDOCS)) {
  console.error('usage: arigl_web_smoke.mjs --web DIR --docset DIR --chrome PATH ' +
                '[--pydocs DIR [--expect-pil]] [--wasmdocs DIR] [--arisrv PATH] [--isolated] ' +
                '[--shots DIR] [--keep]');
  process.exit(2);
}
// ariglx-web's package (ariglx.js, python312.zip); --pydocs and --wasmdocs are for it alone.
const PYTHON = fs.existsSync(path.join(WEB, 'ariglx.js'));
for (const [flag, dir] of [['--pydocs', PYDOCS], ['--wasmdocs', WASMDOCS]])
  if (dir && !PYTHON) {
    console.error(`${flag}: ${WEB} is not ariglx-web (no ariglx.js)`);
    process.exit(2);
  }
if (WASMDOCS && !fs.existsSync(path.join(WASMDOCS, 'guest.wasm'))) {
  console.error(`--wasmdocs: ${WASMDOCS} has no guest.wasm (build the ariglx_wasm_guests target)`);
  process.exit(2);
}
// big.wasm: the test guest with a custom section of 9 MiB after it, so the module is over the 8 MB
// Chrome compiles and instantiates on the page's own thread. A custom section changes nothing the
// guest does, and the browser backend reads past it as the engine does.
function bigGuest() {
  const leb = n => {
    const out = [];
    do {
      let b = n & 0x7f;
      n >>>= 7;
      if (n) b |= 0x80;
      out.push(b);
    } while (n);
    return out;
  };
  const name = Buffer.from('ari.smoke.padding');
  const pad = Buffer.alloc(9 * 1024 * 1024);
  const body = Buffer.concat([Buffer.from(leb(name.length)), name, pad]);
  return Buffer.concat([fs.readFileSync(path.join(WASMDOCS, 'guest.wasm')),
                        Buffer.from([0x00, ...leb(body.length)]), body]);
}
const TIMEOUT_MS = Number(process.env.ARIGL_WEB_SMOKE_TIMEOUT_MS || 180000);

const CSP = "default-src 'self'; script-src 'self' 'wasm-unsafe-eval'; style-src 'self'; " +
            "connect-src 'self'; img-src 'self' data: blob:";
const TYPES = {'.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css',
               '.wasm': 'application/wasm', '.json': 'application/json', '.ari': 'text/plain',
               '.py': 'text/plain', '.zip': 'application/zip'};

// URL path -> file: /apps/app/<shell file> from WEB, the rest of /apps/ from DOCSET. /apps/cfg/ is
// the same app with a page config (CONFIG) as an app like nicotina's would have: the network on for
// the page's own origin (--net), and that origin as a document argument.
const CONFIG = JSON.stringify({flags: ['--net'], args: ['--instance', '{origin}']});
// /apps/pyprog/: a Python program in place of the document, and the document it loads (a program's
// own files are not followed, so the page preloads them).
const PY_CONFIG = JSON.stringify({src: 'program.py', preload: ['program.ari']});
// /apps/data/: the repository's examples/data. /apps/tiler/ is the app again, with a page config
// that preloads the contour tiler's series from there (a series is its .ser and the numbered
// section files beside it, which no reference in the document names): sections 14 to 33, the ones
// contour_tiler.ari reads.
const EXAMPLES_DATA = fileURLToPath(new URL('../../../../examples/data/', import.meta.url));
const SERIES = '../data/contours/kuwajima2019/VYLNH_20181017';
const TILER_CONFIG = JSON.stringify({
  preload: [`${SERIES}.ser`, ...Array.from({length: 20}, (_, i) => `${SERIES}.${14 + i}`)],
});
// /apps/mol/: the app again, preloading the PDB file molecule.ari's mesh_lab reads (a node's
// source file is not a reference the page follows; molecule_nodes.ari's data: entry names the same
// file).
const MOL_CONFIG = JSON.stringify({preload: ['../data/molecules/1grl.pdb']});
// /apps/pix/ and /apps/pixsixel/: ari.html with a page config asking for pictures in pixels
// (iTerm2 images; Sixel, whose cell size the page measures), on pixels.ari's picture, the
// repository's src/ari/tests/media/checker.png preloaded beside the page.
const PIX_CONFIG = JSON.stringify({src: 'pixels.ari', flags: ['--graphics', 'iterm'],
                                   preload: ['checker.png']});
const PIX_SIXEL_CONFIG = JSON.stringify({src: 'pixels.ari', flags: ['--graphics', 'sixel'],
                                         preload: ['checker.png']});
const CHECKER = fileURLToPath(new URL('../../../ari/tests/media/checker.png', import.meta.url));
// /apps/flaky/: the app again, preloading blob.bin, which the server sends whole except the first
// time: then it promises all of it (Content-Length) and drops the connection half-way, as a cut-off
// download does. arigl must ask again past the browser's cache (cache: 'reload'), so the page runs.
const FLAKY_CONFIG = JSON.stringify({preload: ['blob.bin']});
// /apps/silent/: the app again, as a conference client (arigl's CVC_ARIADNE_RELAY) of
// /apps/silent-relay on this server. That end takes the WebSocket upgrade, sends one empty binary
// frame (an empty Frame: the page has heard from it once) and then nothing, and never closes. The
// page must close the link once it has been silent for 10 s, and dial again: a second upgrade.
const SILENT_CONFIG = JSON.stringify({
  env: {CVC_ARIADNE_RELAY: '{ws_origin}/apps/silent-relay', CVC_ARIADNE_NAME: 'smoke'},
});
const silent = {opens: 0, closes: 0};
// Whether the package's page is a conference client: the single-threaded arigl-web, whose module
// has the WebSocket transport (the browser's WebSocket API in arigl.js's glue, as cyprty's stage.sh
// checks). Not ariglx-web, built without the transport (CVC_ENABLE_WS off), where
// CVC_ARIADNE_RELAY runs the document locally. Nor the threaded (wasm-mt) arigl-web:
// build-wasm.sh builds the transport single-threaded only (libopus has no -pthread wasm build), so
// a threaded package (served --isolated) runs the document locally too. A threaded glue has the
// WebSocket API all the same, so the glue alone can't tell. If a threaded build gains the
// transport, drop the !ISOLATED here.
const HAS_WS = !PYTHON && !ISOLATED && fs.existsSync(path.join(WEB, 'arigl.js')) &&
               fs.readFileSync(path.join(WEB, 'arigl.js'), 'utf8').includes('emscripten_websocket');
function silentRelay(req, socket) {
  const key = req.headers['sec-websocket-key'];
  if (!key) return socket.destroy();
  const accept = crypto.createHash('sha1')
                     .update(key + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
  silent.opens++;
  socket.write('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n' +
               `Connection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`);
  socket.write(Buffer.from([0x82, 0x00])); // one empty binary frame, then silence
  // The page's close frame (opcode 8; a client's frames are masked) is all this end reads.
  socket.on('data', d => { if (d.length && (d[0] & 0x0f) === 0x08) { silent.closes++; socket.end(); } });
  socket.on('error', () => {});
}
// /apps/mounted/ (--arisrv): two applications in a mounts: slot, each with a relay: block
// (transfix/libcvc#1683): src/arisrv/tests/mounted_apps_web.ari and the documents it mounts, which
// the page preloads (a mounts: entry's document is not a reference the page follows). The page's
// --relay is the relay this test runs, through /apps/mounted-relay; beta's token is its own.
const MOUNTED_DIR = fileURLToPath(new URL('../../../arisrv/tests/', import.meta.url));
const MOUNTED_CONFIG = JSON.stringify({
  src: 'mounted_apps_web.ari',
  flags: ['--relay', '{ws_origin}/apps/mounted-relay', '--relay-room', 'ctest'],
  env: {MOUNTED_BETA_TOKEN: 'beta-token-0123456789'},
  preload: ['mounted_apps/alpha_web.ari', 'mounted_apps/beta_web.ari'],
});
const mountedRelay = {proc: null, ws: 0, lines: [], upgrades: 0, open: 0};
// The relay: a stock arisrv on loopback ports, serving room ctest with mounted_apps_server.ari.
const startMountedRelay = () =>
  startRelay(mountedRelay, ['--doc', path.join(MOUNTED_DIR, 'mounted_apps_server.ari')]);
// A stock arisrv on loopback ports serving room ctest, with `extra` flags: r gets its WebSocket
// port (r.ws) and what it printed (r.lines).
async function startRelay(r, extra) {
  r.proc = spawn(ARISRV, ['--room', 'ctest', '--state-listen', '127.0.0.1:0', '--media-listen',
                          '127.0.0.1:0', '--ws-listen', '127.0.0.1:0', ...extra],
                 {stdio: ['ignore', 'pipe', 'pipe']});
  let serving = false;
  const take = d => {
    for (const line of d.toString().split('\n')) {
      if (!line) continue;
      r.lines.push(line);
      const m = /websocket \(browser\) clients: ws=\S+?:(\d+)/.exec(line);
      if (m) r.ws = Number(m[1]);
      if (line.includes("serving room '")) serving = true;
    }
  };
  r.proc.stdout.on('data', take);
  r.proc.stderr.on('data', take);
  process.on('exit', () => { try { r.proc.kill(); } catch {} });
  for (const until = Date.now() + 60000; Date.now() < until; await sleep(100))
    if (r.ws && serving) return;
  throw new Error('arisrv did not serve its room:\n' + r.lines.join('\n'));
}
// /apps/mounted-relay: the page's WebSocket, passed through to the relay's WebSocket port as it
// came (its upgrade request, then both ways).
const mountedRelayProxy = (req, socket, head) => relayProxy(mountedRelay, req, socket, head);
// The page's WebSocket passed through to r's relay; `tap`, when given, sees what the page sends.
function relayProxy(r, req, socket, head, tap) {
  r.upgrades++;
  r.open++;
  let closed = false;
  const up = net.connect(r.ws, '127.0.0.1', () => {
    let raw = `GET / HTTP/1.1\r\n`;
    for (let i = 0; i < req.rawHeaders.length; i += 2)
      raw += req.rawHeaders[i].toLowerCase() === 'host'
                 ? `Host: 127.0.0.1:${r.ws}\r\n`
                 : `${req.rawHeaders[i]}: ${req.rawHeaders[i + 1]}\r\n`;
    up.write(raw + '\r\n');
    if (head && head.length) up.write(head);
    if (tap) socket.on('data', tap);
    socket.pipe(up);
    up.pipe(socket);
  });
  const end = () => {
    if (!closed) r.open--;
    closed = true;
    socket.destroy();
    up.destroy();
  };
  up.on('error', end);
  socket.on('error', end);
  up.on('close', end);
  socket.on('close', end);
}
// /apps/hidden/ (--arisrv): a page whose tab goes to the background. Its document joins room ctest
// through /apps/hidden-relay, counts its ticks and shows a floor. Its relay is an arisrv of its own
// that reaps only after 60 s, so the page's link is what is tested.
const HIDDEN_CONFIG = JSON.stringify({
  src: 'hidden.ari',
  flags: ['--relay', '{ws_origin}/apps/hidden-relay', '--relay-room', 'ctest'],
});
const HIDDEN_DOC = 'meta: { name: hidden }\nrelay:\n  subscribe: [hid]\n' +
                   'init: (state-set "ticks" "0")\n' +
                   'on_tick: (state-set "ticks" (str (+ 1 (int (state-get "ticks")))))\n' +
                   'scene:\n  nodes:\n    - node: floor\n      source: { plane: { size: 10 } }\n';
// The page's WebGL draws and clears, counted (window.__draws): a hidden page makes none.
const DRAWS = 'window.__draws = 0; for (const C of [window.WebGLRenderingContext, ' +
              'window.WebGL2RenderingContext]) if (C) for (const m of ["clear", "drawArrays", ' +
              '"drawElements", "drawArraysInstanced", "drawElementsInstanced", ' +
              '"drawRangeElements"]) { const f = C.prototype[m]; if (f) C.prototype[m] = ' +
              'function() { ++window.__draws; return f.apply(this, arguments); }; }';
// What the page sent its relay: each Ping's quiet_ms and when (ms since the epoch), and its close
// frames; with the relay's sockets (upgrades, open).
const hiddenRelay = {proc: null, ws: 0, lines: [], upgrades: 0, open: 0, pings: [], closes: 0};
// The page's frames on one connection: a client's frames are masked (RFC 6455 5.3), each binary one
// a state_transport Frame, whose ping (field 10) carries quiet_ms (Ping field 3).
function hiddenTap() {
  let buf = Buffer.alloc(0), msg = [];
  const varint = (b, o) => {
    let v = 0, mul = 1;
    for (;;) {
      const x = b[o.at++];
      v += (x & 0x7f) * mul;
      mul *= 128;
      if (!(x & 0x80)) return v;
    }
  };
  // Each field of a protobuf message: [number, wire type, varint value or bytes].
  const fields = b => {
    const out = [], o = {at: 0};
    while (o.at < b.length) {
      const key = varint(b, o), wt = key & 7;
      if (wt === 0) out.push([Math.floor(key / 8), wt, varint(b, o)]);
      else if (wt === 1 || wt === 5) o.at += wt === 1 ? 8 : 4;
      else if (wt === 2) {
        const n = varint(b, o);
        out.push([Math.floor(key / 8), wt, b.subarray(o.at, o.at + n)]);
        o.at += n;
      } else break;
    }
    return out;
  };
  const frame = payload => {
    for (const [n, wt, v] of fields(payload)) {
      if (n !== 10 || wt !== 2) continue;
      const q = fields(v).find(([m, t]) => m === 3 && t === 0);
      hiddenRelay.pings.push({at: Date.now(), quiet: q ? q[2] : 0});
    }
  };
  return d => {
    buf = Buffer.concat([buf, d]);
    for (;;) {
      if (buf.length < 2) return;
      let len = buf[1] & 0x7f, at = 2;
      if (len === 126) {
        if (buf.length < 4) return;
        len = buf.readUInt16BE(2);
        at = 4;
      } else if (len === 127) {
        if (buf.length < 10) return;
        len = Number(buf.readBigUInt64BE(2));
        at = 10;
      }
      const masked = !!(buf[1] & 0x80);
      if (buf.length < at + (masked ? 4 : 0) + len) return;
      const mask = masked ? buf.subarray(at, at + 4) : null;
      at += masked ? 4 : 0;
      const payload = Buffer.from(buf.subarray(at, at + len));
      if (mask) for (let i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];
      const fin = !!(buf[0] & 0x80), op = buf[0] & 0x0f;
      buf = buf.subarray(at + len);
      if (op === 8) hiddenRelay.closes++;
      if (op === 2 || op === 0) {
        msg.push(payload);
        if (fin) {
          frame(Buffer.concat(msg));
          msg = [];
        }
      }
    }
  };
}
// /apps/shell/: the Ariadne shell (components/shell.ari) as the page's document, as sublevels'
// client page stages it (its src, with --catalog), on a catalog of two of the examples' small
// applications: Counter, whose menu is Add one and Reset and whose window is Count, and JSON feed,
// with a window of its own (Feed). Their documents and icons come from examples/ariadne/documents
// and are preloaded with the catalog: the shell's catalog is data, not a reference the page
// follows.
const SHELL_DOC = fileURLToPath(new URL('../../../cvc/ariadne/components/shell.ari', import.meta.url));
const SHELL_APPS = fileURLToPath(new URL('../../../../examples/ariadne/documents/', import.meta.url));
const SHELL_CATALOG = JSON.stringify({demos: [
  {slug: 'counter', title: 'Counter', desc: 'Add one', doc: 'apps/counter.ari'},
  {slug: 'json_feed', title: 'JSON feed', desc: 'A window of its own', doc: 'json_feed.ari'},
]});
const SHELL_CONFIG = JSON.stringify({
  src: 'shell.ari',
  args: ['--catalog', 'apps.json'],
  preload: ['apps.json', 'apps/counter.ari', 'json_feed.ari',
            ...['counter', 'json_feed'].flatMap(a => [16, 32, 64].map(n => `icons/${a}-${n}.png`))],
});
const FLAKY_BLOB = Buffer.alloc(256 * 1024, 7);
const flaky = {hits: 0, reloads: 0};
function serveFlaky(req, res) {
  flaky.hits++;
  if (/no-cache/.test(req.headers.pragma || '')) flaky.reloads++;
  res.writeHead(200, {'Content-Type': 'application/octet-stream', 'Cache-Control': 'no-cache',
                      'Content-Length': String(FLAKY_BLOB.length), ...ISOLATION});
  if (flaky.hits > 1) return res.end(FLAKY_BLOB);
  res.write(FLAKY_BLOB.subarray(0, FLAKY_BLOB.length / 2), () => res.socket.destroy());
}
function fileFor(urlPath) {
  const p = decodeURIComponent(urlPath);
  if (!p.startsWith('/apps/') || p.includes('..')) return null;
  let rest = p.slice('/apps/'.length);
  if (rest === 'cfg/ariadne.config.json') return {json: CONFIG};
  if (rest === 'tiler/ariadne.config.json') return {json: TILER_CONFIG};
  if (rest === 'mol/ariadne.config.json') return {json: MOL_CONFIG};
  if (rest === 'flaky/ariadne.config.json') return {json: FLAKY_CONFIG};
  if (rest === 'silent/ariadne.config.json') return {json: SILENT_CONFIG};
  if (ARISRV && rest === 'mounted/ariadne.config.json') return {json: MOUNTED_CONFIG};
  if (ARISRV && rest === 'hidden/ariadne.config.json') return {json: HIDDEN_CONFIG};
  if (ARISRV && rest === 'hidden/hidden.ari') return {body: HIDDEN_DOC, type: 'text/plain'};
  if (ARISRV && rest.startsWith('hidden/')) rest = 'app/' + rest.slice('hidden/'.length);
  if (ARISRV && rest.startsWith('mounted/')) {
    const name = rest.slice('mounted/'.length);
    if (name === '' || name === 'index.html') return path.join(WEB, 'index.html');
    const shell = path.join(WEB, name);
    if (fs.existsSync(shell) && fs.statSync(shell).isFile()) return shell;
    return path.join(MOUNTED_DIR, name);
  }
  if (rest.startsWith('shell/')) {
    const name = rest.slice('shell/'.length);
    if (name === 'ariadne.config.json') return {json: SHELL_CONFIG};
    if (name === 'apps.json') return {json: SHELL_CATALOG};
    if (name === 'shell.ari') return SHELL_DOC;
    if (name === '' || name === 'index.html') return path.join(WEB, 'index.html');
    const shell = path.join(WEB, name);
    if (fs.existsSync(shell) && fs.statSync(shell).isFile()) return shell;
    return path.join(SHELL_APPS, name);
  }
  if (rest === 'pix/ariadne.config.json') return {json: PIX_CONFIG};
  if (rest === 'pixsixel/ariadne.config.json') return {json: PIX_SIXEL_CONFIG};
  if (rest === 'pix/checker.png' || rest === 'pixsixel/checker.png') return CHECKER;
  if (rest.startsWith('data/')) return path.join(EXAMPLES_DATA, rest.slice('data/'.length));
  if (rest.startsWith('tiler/')) rest = 'app/' + rest.slice('tiler/'.length);
  if (rest.startsWith('mol/')) rest = 'app/' + rest.slice('mol/'.length);
  if (rest.startsWith('flaky/')) rest = 'app/' + rest.slice('flaky/'.length);
  if (rest.startsWith('silent/')) rest = 'app/' + rest.slice('silent/'.length);
  if (rest.startsWith('pix/')) rest = 'app/' + rest.slice('pix/'.length);
  if (rest.startsWith('pixsixel/')) rest = 'app/' + rest.slice('pixsixel/'.length);
  if (PYDOCS && rest === 'pyprog/ariadne.config.json') return {json: PY_CONFIG};
  if (PYDOCS && (rest.startsWith('py/') || rest.startsWith('pyprog/'))) {
    const name = rest.slice(rest.indexOf('/') + 1);
    if (name === '' || name === 'index.html') return path.join(WEB, 'index.html');
    const shell = path.join(WEB, name);
    if (fs.existsSync(shell) && fs.statSync(shell).isFile()) return shell;
    return path.join(PYDOCS, name);
  }
  if (WASMDOCS && rest.startsWith('wasm/')) {
    const name = rest.slice('wasm/'.length);
    if (name === '' || name === 'index.html') return path.join(WEB, 'index.html');
    if (name === 'big.wasm') return {body: bigGuest(), type: TYPES['.wasm']};
    const shell = path.join(WEB, name);
    if (fs.existsSync(shell) && fs.statSync(shell).isFile()) return shell;
    return path.join(WASMDOCS, name);
  }
  if (rest.startsWith('cfg/')) rest = 'app/' + rest.slice(4);
  if (rest === 'app/' || rest === 'app/index.html') return path.join(WEB, 'index.html');
  const shell = rest.startsWith('app/') ? path.join(WEB, rest.slice(4)) : null;
  if (shell && fs.existsSync(shell) && fs.statSync(shell).isFile()) return shell;
  return path.join(DOCSET, rest);
}

// --isolated: on every response, so a fetch the page makes is never the one that breaks isolation.
const ISOLATION = ISOLATED ? {'Cross-Origin-Opener-Policy': 'same-origin',
                              'Cross-Origin-Embedder-Policy': 'require-corp',
                              'Cross-Origin-Resource-Policy': 'same-origin'} : {};

// /apps/up: a resumable upload endpoint, as txwtf's PATCH /social/files/resumable/{id} is. A
// PATCH appends its body at Upload-Offset and answers {"offset": N}, or a 409 with the offset it
// has when the client's is elsewhere.
let uploaded = Buffer.alloc(0);
function upload(req, res) {
  const parts = [];
  req.on('data', d => parts.push(d));
  req.on('end', () => {
    const body = Buffer.concat(parts);
    const json = (status, value, headers = {}) => {
      res.writeHead(status, {'Content-Type': 'application/json', ...ISOLATION, ...headers});
      res.end(JSON.stringify(value));
    };
    if (req.method !== 'PATCH') return json(405, {});
    if (req.headers['upload-offset'] !== String(uploaded.length))
      return json(409, {detail: 'Offset mismatch'}, {'Upload-Offset': String(uploaded.length)});
    uploaded = Buffer.concat([uploaded, body]);
    json(200, {offset: uploaded.length});
  });
}
// The file the test hands the page's picker: 5000 bytes, five chunks, the last one short.
const PICKED = Array.from({length: 5000}, (_, i) => (i * 7 + 3) % 251);

// Every path the page asked for, for the gate's cases (cleared before each of them).
let requested = [];
// Every request of the current case, for one that fails: when it came (ms into the case), its path,
// its status, and whether the whole response went out ('cut': the connection closed first).
let served = [];
let caseStart = Date.now();
const since = () => Date.now() - caseStart;
const server = http.createServer((req, res) => {
  requested.push(new URL(req.url, 'http://x').pathname);
  const rec = {at: since(), path: new URL(req.url, 'http://x').pathname, status: 0, end: ''};
  served.push(rec);
  res.on('finish', () => { rec.status = res.statusCode; rec.end = rec.end || 'sent'; });
  res.on('close', () => { rec.status = res.statusCode; rec.end = rec.end || 'cut'; });
  if (new URL(req.url, 'http://x').pathname === '/apps/up') return upload(req, res);
  if (new URL(req.url, 'http://x').pathname === '/apps/flaky/blob.bin') return serveFlaky(req, res);
  const f = fileFor(new URL(req.url, 'http://x').pathname);
  if (f && f.json) {
    res.writeHead(200, {'Content-Type': 'application/json', 'Cache-Control': 'no-cache',
                        ...ISOLATION});
    res.end(f.json);
    return;
  }
  if (f && f.body) {
    res.writeHead(200, {'Content-Type': f.type, 'Cache-Control': 'no-cache',
                        'Content-Security-Policy': CSP, ...ISOLATION});
    res.end(f.body);
    return;
  }
  if (!f || !fs.existsSync(f) || !fs.statSync(f).isFile()) {
    res.writeHead(404, {'Content-Type': 'text/plain', ...ISOLATION});
    res.end('not found');
    return;
  }
  const headers = {'Content-Type': TYPES[path.extname(f)] || 'application/octet-stream',
                   'Cache-Control': 'no-cache', ...ISOLATION};
  headers['Content-Security-Policy'] = CSP;
  res.writeHead(200, headers);
  fs.createReadStream(f).pipe(res);
});
server.on('upgrade', (req, socket, head) => {
  if (new URL(req.url, 'http://x').pathname === '/apps/silent-relay') return silentRelay(req, socket);
  if (ARISRV && new URL(req.url, 'http://x').pathname === '/apps/mounted-relay')
    return mountedRelayProxy(req, socket, head);
  if (ARISRV && new URL(req.url, 'http://x').pathname === '/apps/hidden-relay')
    return relayProxy(hiddenRelay, req, socket, head, hiddenTap());
  socket.destroy();
});
await new Promise(r => server.listen(0, '127.0.0.1', r));
const PORT = server.address().port;
const ORIGIN = `http://127.0.0.1:${PORT}`;

const sleep = ms => new Promise(r => setTimeout(r, ms));

// A page whose main thread is blocked (a hung module) never answers a call that runs on that
// thread, Runtime.evaluate or Page.captureScreenshot, and one already pending when it blocks never
// answers either. Each such call gives up after ms with null, so a hung page fails its case on the
// timeout rather than holding the run.
function withTimeout(promise, ms) {
  let timer;
  const expired = new Promise(r => { timer = setTimeout(() => r(null), ms); });
  return Promise.race([promise, expired]).finally(() => clearTimeout(timer));
}

// A DevTools socket (the browser's, or a page's): send(method, params, ms) gives the reply, or null
// once ms have gone by or the socket closed; on(f) hears every event.
async function devtoolsSocket(url) {
  const ws = new WebSocket(url);
  await new Promise((res, rej) => { ws.onopen = res; ws.onerror = rej; });
  let id = 0;
  const pending = new Map(), listeners = [];
  const stats = {messages: 0, lastAt: 0};
  ws.onmessage = e => {
    const m = JSON.parse(e.data);
    stats.messages++;
    stats.lastAt = Date.now();
    if (m.id) {
      const p = pending.get(m.id);
      pending.delete(m.id);
      if (p) p(m);
    } else {
      for (const f of listeners) f(m);
    }
  };
  ws.onclose = () => {
    for (const p of pending.values()) p(null);
    pending.clear();
  };
  const send = (method, params = {}, ms = 0, sessionId = undefined) => {
    const n = ++id;
    const reply = new Promise(res => {
      pending.set(n, res);
      try {
        ws.send(JSON.stringify({id: n, method, params, sessionId}));
      } catch (e) {
        pending.delete(n);
        res(null);
      }
    });
    if (!ms) return reply;
    return withTimeout(reply, ms).then(m => {
      pending.delete(n);
      return m;
    });
  };
  return {send, on: f => listeners.push(f), close: () => ws.close(), stats};
}

// Chrome, headless, with a profile of its own (removed at exit, however the run ends), its
// DevTools endpoint on a port it picks, and a DevTools socket on the browser. What it writes to
// stderr is kept (the last 500 lines, timed) for a case that fails: a GPU process or a renderer
// that died says so there.
async function startChrome() {
  const profile = tempDir('arigl-web-smoke-');
  const proc = child(spawn(CHROME, [
    '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${profile}`,
    '--no-first-run', '--no-default-browser-check', '--no-sandbox',
    '--enable-unsafe-swiftshader', '--use-angle=swiftshader', '--ignore-gpu-blocklist',
    // Chrome 158 and 159 on Linux: the sampling heap profiler, which Chrome turns on in a random
    // few of its sessions, unwinds a stack by its frame pointers, and from a WebAssembly JSPI
    // stack (these pages' main runs on one) it scans past the stack's top into its guard page and
    // the renderer dies of a SIGSEGV (crbug.com/558415432). Chromium main@{#1753072}, in Chrome
    // 160, turns this guard on by default on Linux; this turns it on in the Chromes before.
    // And Chrome's intensive wake-up throttling after 10 s hidden, not 5 min: from then on a hidden
    // page's chained timers wake once a minute (the hidden-tab case).
    '--enable-features=StackScanMaxFramePointerToStackEndGap,' +
        'IntensiveWakeUpThrottling:grace_period_seconds/10',
    '--window-size=1024,768', 'about:blank'], {stdio: ['ignore', 'ignore', 'pipe']}));
  const stderr = [];
  let partial = '';
  const devtools = await new Promise((resolve, reject) => {
    const said = () => stderr.map(([, l]) => l).join('\n');
    const t = setTimeout(() => reject(new Error('Chrome did not start:\n' + said())), 30000);
    proc.stderr.on('data', d => {
      const lines = (partial + d).split('\n');
      partial = lines.pop();
      for (const l of lines) {
        stderr.push([Date.now(), l]);
        if (stderr.length > 500) stderr.shift();
        const m = /DevTools listening on (ws:\/\/[^\s]+)/.exec(l);
        if (m) { clearTimeout(t); resolve(new URL(m[1])); }
      }
    });
    proc.on('exit', c => reject(new Error(`Chrome exited (${c}):\n` + said())));
  });
  const browser = await devtoolsSocket(devtools.href);
  // A renderer that dies: which target, when, and how (Chrome's termination status, and the
  // signal or exit code).
  const crashes = new Map();
  browser.on(m => {
    if (m.method === 'Target.targetCrashed')
      crashes.set(m.params.targetId,
                  {at: Date.now(), status: m.params.status, errorCode: m.params.errorCode});
  });
  await browser.send('Target.setDiscoverTargets', {discover: true}, 10000);
  return {proc, profile, devtools, browser, stderr, crashes};
}

// Close Chrome over its browser DevTools socket, which stops every process it started. A SIGTERM
// to the main process alone leaves its helpers writing the profile for a moment after it has
// exited. The profile is removed at exit (tmp_dirs.mjs), and one left behind never fails the run.
async function closeChrome(c) {
  const {proc} = c;
  if (proc.exitCode === null && proc.signalCode === null) {
    const exited = new Promise(r => proc.once('exit', () => r('exited')));
    const after = ms => new Promise(r => setTimeout(() => r('timeout'), ms));
    c.browser.send('Browser.close'); // no reply to wait for: it closes
    if (await Promise.race([exited, after(10000)]) === 'timeout') {
      proc.kill('SIGKILL');
      await Promise.race([exited, after(5000)]);
    }
  }
  c.browser.close();
}

let chrome = await startChrome();

// What a page did, from its DevTools events, which arrive even while its main thread is blocked
// (each sent before it blocked): what it printed (the module's stdout and stderr), its exceptions,
// the browser's log for it (a lost WebGL context, a refused fetch), its load, a dialog, a crash.
// Each line is timed in ms from the case's start. The last 200 are kept.
function pageEvents(socket) {
  const lines = [];
  const add = text => {
    lines.push(`${String(since()).padStart(6)} ms  ${text}`);
    if (lines.length > 200) lines.shift();
  };
  socket.on(m => {
    const p = m.params || {};
    if (m.method === 'Runtime.consoleAPICalled')
      add(`console.${p.type}: ` +
          (p.args || []).map(a => a.value !== undefined ? a.value : a.description).join(' '));
    else if (m.method === 'Runtime.exceptionThrown')
      add('exception: ' + ((p.exceptionDetails.exception || {}).description ||
                           p.exceptionDetails.text));
    else if (m.method === 'Log.entryAdded')
      add(`log ${p.entry.source} ${p.entry.level}: ${p.entry.text}` +
          (p.entry.url ? ` (${p.entry.url})` : ''));
    else if (m.method === 'Page.frameNavigated' && !p.frame.parentId)
      add('navigated: ' + p.frame.url);
    else if (m.method === 'Page.domContentEventFired' || m.method === 'Page.loadEventFired')
      add(m.method.replace('Page.', ''));
    else if (m.method === 'Page.javascriptDialogOpening')
      add(`dialog ${p.type}: ${p.message}`);
    else if (m.method === 'Inspector.targetCrashed' || m.method === 'Inspector.detached')
      add(m.method + (p.reason ? ': ' + p.reason : ''));
  });
  return lines;
}

// One page per case, driven through its own DevTools socket. It opens blank, gets a listener that
// records the page's CSP violations (injected by DevTools, so the policy does not apply to it),
// then goes to the case's URL. Each page has a browser context of its own, as an incognito window
// has: its own renderer processes, HTTP cache and connections, so nothing one case leaves behind
// (a renderer still busy, a cached or half-sent response) reaches the next, and closing it ends
// its processes whatever state they are in.
async function openPage(url, inject) {
  const {browser, devtools, crashes} = chrome;
  const ctx = await browser.send('Target.createBrowserContext', {disposeOnDetach: true}, 10000);
  const browserContextId = ctx.result.browserContextId;
  const t = await browser.send('Target.createTarget', {url: 'about:blank', browserContextId},
                               10000);
  const targetId = t.result.targetId;
  const socket = await devtoolsSocket(`ws://${devtools.host}/devtools/page/${targetId}`);
  const events = pageEvents(socket);
  const {send} = socket;
  // Settles when the page's renderer dies. A call pending then never gets its answer, so each one
  // races this rather than waiting out its timeout.
  let crashedAt = 0;
  const died = new Promise(res => socket.on(m => {
    if (m.method === 'Inspector.targetCrashed') {
      crashedAt = Date.now();
      res();
    }
  }));
  // How the renderer died, once it has: when, and Chrome's termination status and code, which
  // reach the browser's socket a moment after the page's own socket hears of it.
  const crashed = () => crashedAt ? Object.assign({at: crashedAt}, crashes.get(targetId)) : null;
  // The reply's value; undefined when the page gave no answer in 10 s (or died), null when the
  // expression threw.
  const evaluate = async expr => {
    const m = await Promise.race([
      send('Runtime.evaluate', {expression: expr, returnByValue: true}, 10000), died]);
    if (!m) return undefined;
    return m.result && m.result.result && !m.result.exceptionDetails ? m.result.result.value :
                                                                         null;
  };
  await send('Page.enable');
  await send('Runtime.enable');
  await send('Log.enable');
  await send('Page.addScriptToEvaluateOnNewDocument', {
    source: 'window.__csp = []; document.addEventListener("securitypolicyviolation", ' +
            'e => window.__csp.push(e.effectiveDirective + " " + (e.blockedURI || "inline")));'});
  if (inject) await send('Page.addScriptToEvaluateOnNewDocument', {source: inject});
  await send('Page.navigate', {url});
  const close = async () => {
    socket.close();
    await browser.send('Target.disposeBrowserContext', {browserContextId}, 10000);
  };
  // False, and no file, when the page gave no picture (a blocked page gives none in 15 s).
  const screenshot = async file => {
    const m = await Promise.race([send('Page.captureScreenshot', {format: 'png'}, 15000), died]);
    if (!(m && m.result && m.result.data)) return false;
    fs.writeFileSync(file, Buffer.from(m.result.data, 'base64'));
    return true;
  };
  // A mouse event as the page's own input (CSS px over the page), for a case that drives it.
  const mouse = async params => {
    await Promise.race([send('Input.dispatchMouseEvent', params, 10000), died]);
  };
  return {evaluate, screenshot, close, events, targetId, stats: socket.stats, crashed, mouse,
          browserContextId, send};
}

// The same page asked over a second channel while its own socket gets no answers: a session on the
// browser's socket (Target.attachToTarget, flattened), which reaches the page's renderer by
// another way. An answer here means the page's main thread is free and the page's own socket is
// what stopped; none means the page itself is not answering.
async function probePage(page) {
  const {browser} = chrome;
  const a = await browser.send('Target.attachToTarget', {targetId: page.targetId, flatten: true},
                               5000);
  const sessionId = a && a.result && a.result.sessionId;
  if (!sessionId)
    return `attach over the browser's socket: ${a ? JSON.stringify(a.error) : 'no answer'}`;
  const r = await browser.send('Runtime.evaluate', {
    expression: 'JSON.stringify({href: location.href, ready: document.readyState,' +
                ' state: window.ariadneWeb ? ariadneWeb.state : null})',
    returnByValue: true}, 5000, sessionId);
  browser.send('Target.detachFromTarget', {sessionId}, 5000);
  return 'evaluate over the browser\'s socket: ' +
         (r ? (r.result && r.result.result ? r.result.result.value : JSON.stringify(r.error)) :
              'no answer in 5 s');
}

// Chrome's processes while a page is not answering: each one's type, the CPU it used over two
// seconds and its memory, and (on Linux, from ps) the state and kernel wait of its main threads,
// so a log says whether the page's renderer was busy or waiting, and on what (the GPU process,
// say). Then the machine's load and free memory.
async function processReport() {
  const out = [];
  const info = async () => {
    const m = await chrome.browser.send('SystemInfo.getProcessInfo', {}, 5000);
    return new Map(((m && m.result && m.result.processInfo) || []).map(p => [p.id, p]));
  };
  const a = await info();
  await sleep(2000);
  const b = await info();
  let threads = [];
  if (process.platform === 'linux') {
    try {
      threads = execFileSync('ps', ['-eLo', 'pid=,ppid=,stat=,wchan:32=,time=,rss=,comm='],
                             {encoding: 'utf8'}).split('\n').map(l => l.trim().split(/\s+/));
    } catch (e) {
      out.push('ps: ' + e.message);
    }
  }
  for (const [id, p] of b) {
    const cpu = a.has(id) ? (p.cpuTime - a.get(id).cpuTime).toFixed(2) : '?';
    const mine = threads.filter(t => Number(t[0]) === id);
    const rss = mine.length ? ` rss ${Math.round(Number(mine[0][5]) / 1024)} MB` : '';
    out.push(`${p.type} ${id}: ${cpu} s of CPU in 2 s${rss}`);
    for (const t of mine.filter(t => /^Cr|^Viz|^Compositor|^chrome$/.test(t[6])))
      out.push(`  ${t[6]} ${t[2]} wchan ${t[3]} time ${t[4]}`);
  }
  const mb = n => Math.round(n / 1048576);
  out.push(`load ${os.loadavg().map(x => x.toFixed(1)).join(' ')}, ` +
           `free ${mb(os.freemem())} of ${mb(os.totalmem())} MB`);
  return out;
}

// How long a page may go without answering before the case calls it hung and reports Chrome's
// processes. Whatever runs on the page's main thread (the module's start, an import, a frame)
// yields far sooner, and a call it is held behind waits up to 10 s, so 30 s is three unanswered
// calls in a row.
const HUNG_MS = 30000;

// Wait until the case's check passes, or the page has left 'loading' and a few seconds more have
// gone by (ari draws after it reports running; GRACE_MS, 15 s unless the case says); the state, the
// runtime's output, the terminal text.
async function settle(page, check, GRACE_MS = 15000) {
  const start = Date.now(), until = start + TIMEOUT_MS;
  let settledAt = 0, runningMs = 0, answered = start, hung = null, last = null;
  for (;;) {
    const s = await page.evaluate(
        'JSON.stringify(window.ariadneWeb ? {state: ariadneWeb.state, log: ariadneWeb.log,' +
        ' text: ariadneWeb.text ? ariadneWeb.text() : "", csp: window.__csp || [],' +
        ' warnings: ariadneWeb.warnings || [], out: window.__out || [],' +
        ' needs: ariadneWeb.needs || null,' +
        ' isolated: self.crossOriginIsolated === true, sab: typeof SharedArrayBuffer,' +
        // ari.html with PIXELS injected: how often xterm.js's image layer had the picture
        ' pixels: window.__pixels || null,' +
        ' warning: (w => w && !w.hidden ? w.textContent : "")(' +
        '    document.getElementById("warning")),' +
        ' status: document.getElementById("status").textContent} : null)');
    const v = s ? JSON.parse(s) : null;
    if (s !== undefined) answered = Date.now();
    if (v) last = v;
    // A page whose renderer died will not answer again: the case ends here, with how it died.
    if (page.crashed()) {
      if (!page.crashed().status) await sleep(1000); // the status, from the browser's socket
      const crash = Object.assign(page.crashed(), {in: page.crashed().at - start,
                                                   was: last ? last.state : null});
      return Object.assign(last || {log: [], text: '', status: '', csp: [], warnings: [], out: []},
                           {state: 'crashed', crash, runningMs});
    }
    // How long the page took to run its document, from the navigation (to within the poll).
    if (v && v.state === 'running' && !runningMs) runningMs = Date.now() - start;
    if (v) v.runningMs = runningMs;
    if (v && check(v)) return v;
    if (v && v.state !== 'loading' && !settledAt) settledAt = Date.now();
    if (!hung && Date.now() - answered >= HUNG_MS) {
      const st = page.stats;
      hung = {silentFrom: answered - start, report: [
        `the page's socket: ${st.messages} message(s), the last ${
            st.lastAt ? `${((st.lastAt - start) / 1000).toFixed(1)} s in` : 'never'}`,
        await probePage(page), ...await processReport()]};
    }
    if ((settledAt && Date.now() > settledAt + GRACE_MS) || Date.now() > until) {
      const end = last || {state: 'timeout', log: [], text: '', status: '', csp: [], warnings: [],
                           out: []};
      if (hung && s === undefined) hung.atEnd = await processReport();
      return Object.assign(end, {hung, answering: s !== undefined});
    }
    await sleep(500);
  }
}

const cases = [
  {
    name: 'a same-origin document set loads and runs',
    url: `${ORIGIN}/apps/app/?src=main.ari`,
    check: v => v.state === 'running' && v.log.some(l => /3 file\(s\) from/.test(l)) &&
                !v.log.some(l => /could not be resolved|unknown unit/.test(l)),
  },
  {
    name: 'the default document is main.ari',
    url: `${ORIGIN}/apps/app/`,
    check: v => v.state === 'running',
  },
  {
    name: 'a cross-origin src is refused',
    // localhost and 127.0.0.1 are different origins on the same server.
    url: `${ORIGIN}/apps/app/?src=${encodeURIComponent(`http://localhost:${PORT}/apps/app/main.ari`)}`,
    check: v => v.state === 'failed' && v.log.some(l => /not this page's origin/.test(l)),
  },
  {
    name: 'a warning while the document runs shows on the page',
    url: `${ORIGIN}/apps/app/?src=warns.ari`,
    check: v => v.state === 'running' &&
                v.warnings.some(w => /on_tick: resident .* failed: ValueError: live/.test(w)) &&
                /ValueError: live in the page/.test(v.warning),
  },
  {
    name: 'a missing document shows the error page',
    url: `${ORIGIN}/apps/app/?src=nope.ari`,
    check: v => v.state === 'failed' && v.log.some(l => /HTTP 404/.test(l)) &&
                /Could not run/.test(v.status),
  },
  {
    name: 'a preload cut off half-way is fetched again past the cache',
    url: `${ORIGIN}/apps/flaky/?src=main.ari`,
    before: () => { flaky.hits = flaky.reloads = 0; },
    check: v => v.state === 'running' && flaky.hits === 2 && flaky.reloads === 1,
  },
];
if (HAS_WS)
  cases.push({
    name: 'a relay link silent for 10 s is closed, and the page dials again',
    url: `${ORIGIN}/apps/silent/?src=main.ari`,
    before: () => { silent.opens = silent.closes = 0; },
    graceMs: 40000,
    check: v => v.state === 'running' && silent.opens >= 2 && silent.closes >= 1 &&
                v.log.some(l => /closing a silent link/.test(l)),
    report: () => [`relay opens ${silent.opens}, closes ${silent.closes}`],
  });
else
  console.log('skip  a relay link silent for 10 s is closed (this package has no WebSocket transport)');
// transfix/libcvc#1683: each application mirrors only its own namespace, under its own scope, and
// each one's room-run and room-call reach the relay (whose answer to the call, "unavailable" naming
// arisrvx --python, only a joined connection gets). alpha shares the page's connection (its
// participant is the page's) and beta has its own (another participant): two sockets to the relay.
const MOUNTED_LINE = new RegExp(
    'mounted apps: alpha=joined beta=joined svc=up/- ops=-/open run=42/43 ' +
    'calls=[^|]*arisrvx --python[^|]* \\| [^|]*arisrvx --python');
// The participant each one joined as, from the page's log: the page's, alpha's and beta's.
const participants = log => {
  const as = re => (log.map(l => re.exec(l)).find(m => m) || [])[1];
  return {page: as(/relay: joining \S+ \(room ctest\) as (\S+)/),
          alpha: as(/relay: Alpha shares \S+ \(room ctest\) as (\S+?),/),
          beta: as(/relay: Beta joining \S+ \(room ctest\) as (\S+?),/)};
};
// What the page prints (Module.print goes to the console).
const CONSOLE = `(() => {
window.__out = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
})();`;
const ownConnections = v => {
  const p = participants(v.log);
  return !!p.page && p.alpha === p.page && !!p.beta && p.beta !== p.page &&
         mountedRelay.open === 2;
};
if (ARISRV && HAS_WS) {
  await startMountedRelay();
  cases.push({
    name: 'two mounted applications join, mirror and call through their own relay connections',
    url: `${ORIGIN}/apps/mounted/`,
    inject: CONSOLE,
    graceMs: 30000,
    check: v => v.state === 'running' && v.out.some(l => MOUNTED_LINE.test(l)) && ownConnections(v),
    report: v => [`relay sockets: ${mountedRelay.upgrades} opened, ${mountedRelay.open} open`,
                  `participants: ${JSON.stringify(participants(v.log))}`,
                  ...v.out.filter(l => /mounted apps:/.test(l)),
                  ...v.log.filter(l => /relay:/.test(l)),
                  ...mountedRelay.lines.slice(-15).map(l => 'arisrv: ' + l)],
  });
} else if (ARISRV) {
  console.log('skip  two mounted applications\' relays (this package has no WebSocket transport)');
}

// A page in a background tab and its relay link (see the top): it joins, goes behind a tab of its
// own browser context, and must ask for quiet, keep running once Chrome holds its timers, keep its
// link while its main thread is held 13 s, and end its ask once in front again. Each step runs,
// failed or not.
async function driveHidden(page) {
  const r = hiddenRelay, lines = [];
  let ok = true;
  const step = (pass, what, why = '') => {
    lines.push(`${pass ? 'ok  ' : 'FAIL'} ${what}${pass || !why ? '' : ` (${why})`}`);
    ok = ok && pass;
    return pass;
  };
  const state = async () => JSON.parse((await page.evaluate(
      'JSON.stringify(window.ariadneWeb && ariadneWeb.ui ? ariadneWeb.ui.state : null)')) || 'null')
      || {};
  const until = async (done, ms) => {
    for (const end = Date.now() + ms; Date.now() < end; await sleep(200))
      if (await done()) return true;
    return false;
  };
  const visibility = () => page.evaluate('document.visibilityState');
  // A Ping after `from` that asks for quiet (yes) or for none.
  const asked = (from, yes) => r.pings.some(p => p.at >= from && (p.quiet > 0) === yes);
  const report = () => {
    lines.push(`  relay sockets: ${r.upgrades} opened, ${r.open} open; the page's close frames: ` +
               r.closes);
    lines.push('  the page\'s pings (s into the case: quiet_ms): ' +
               r.pings.map(p => `${((p.at - caseStart) / 1000).toFixed(1)}:${p.quiet}`).join(' '));
    for (const l of r.lines.filter(l => /reap|left|idle|quiet/i.test(l)).slice(-10))
      lines.push('  arisrv: ' + l);
    return {ok, lines};
  };
  await page.evaluate('ariadneWeb.watchUi(["relay.status", "ticks"])');
  if (!step(await until(async () => (await state())['relay.status'] === 'joined', 60000),
            'the page joins room ctest'))
    return report();
  const shown = await state();
  const draws = () => page.evaluate('window.__draws').then(Number);
  const drawsShown = await draws();
  await sleep(1000);
  if (!step(await draws() > drawsShown, 'shown, it draws', 'no WebGL draw in 1 s'))
    return report();
  const t = await chrome.browser.send(
      'Target.createTarget', {url: 'about:blank', browserContextId: page.browserContextId}, 10000);
  const hider = t && t.result && t.result.targetId;
  const hiddenAt = Date.now();
  if (!step(await until(async () => (await visibility()) === 'hidden', 10000),
            'a tab in front of it hides the page', `ticks ${shown.ticks}`))
    return report();
  step(await until(() => asked(hiddenAt, true), 10000),
       'hidden, it asks its relay for quiet (Ping.quiet_ms)', 'no such Ping in 10 s');
  // Past the 10 s Chrome waits (here) before it holds a hidden page's chained timers to one wake a
  // minute: the page's frames then run on its relay's messages (its Pings, every 2 s).
  await sleep(Math.max(0, hiddenAt + 14000 - Date.now()));
  const ticks0 = Number((await state()).ticks || 0), draws0 = await draws();
  await sleep(10000);
  const ticks = Number((await state()).ticks || 0) - ticks0, drawn = (await draws()) - draws0;
  step(ticks >= 3, `hidden for 14 s, its document still runs: ${ticks} tick(s) in 10 s`,
       'needs 3');
  step(drawn === 0, 'hidden, it draws nothing',
       `${drawn} WebGL draw(s) and clear(s) in those 10 s`);
  // Its main thread held for 13 s (no timer, no message, no answer to a probe), as a browser holds
  // a hidden page's for seconds at a time, past the page's own 10 s for a silent link. (Not frozen
  // with Page.setWebLifecycleState: Chrome closes a frozen page's WebSockets.)
  const before = {upgrades: r.upgrades, closes: r.closes};
  await page.send('Runtime.evaluate',
                  {expression: 'for (const end = Date.now() + 13000; Date.now() < end;);'}, 20000);
  await sleep(5000);
  const after = await state();
  step(r.upgrades === before.upgrades && r.closes === before.closes && r.open === 1 &&
           after['relay.status'] === 'joined',
       'held for 13 s, it keeps its link: no close, no second dial',
       `dials ${r.upgrades - before.upgrades}, closes ${r.closes - before.closes}, open ${
           r.open}, relay.status ${after['relay.status']}`);
  await chrome.browser.send('Target.activateTarget', {targetId: page.targetId}, 10000);
  if (hider) await chrome.browser.send('Target.closeTarget', {targetId: hider}, 10000);
  const shownAt = Date.now();
  if (!step(await until(async () => (await visibility()) === 'visible', 10000),
            'in front again, the page is shown'))
    return report();
  const drawsBack = await draws();
  step(await until(async () => (await draws()) > drawsBack, 10000), 'shown, it draws again',
       'no WebGL draw in 10 s');
  const ended = await until(() => asked(shownAt, false), 10000);
  await sleep(3000);
  const first = r.pings.find(p => p.at >= shownAt && p.quiet === 0);
  step(ended && !r.pings.some(p => first && p.at > first.at && p.quiet > 0),
       'shown, it ends its ask (quiet_ms 0)', 'still asking');
  return report();
}
if (ARISRV && HAS_WS) {
  await startRelay(hiddenRelay, ['--idle-timeout-s', '60']);
  cases.push({
    name: 'a page in a background tab keeps its relay link, and its document runs',
    url: `${ORIGIN}/apps/hidden/`,
    before: () => {
      hiddenRelay.pings = [];
      hiddenRelay.upgrades = hiddenRelay.closes = 0;
    },
    inject: DRAWS,
    check: v => v.state === 'running',
    drive: driveHidden,
  });
} else if (ARISRV) {
  console.log('skip  a page in a background tab keeps its relay link (no WebSocket transport)');
}

// The Ariadne shell's menus, clicked (ARIADNE_SHELL.md 4.9, SH19: each application's menu is a
// submenu of Apps, and the Windows menu groups the windows per application): the page's own
// pointer on the menu titles and items arigl says it drew (ariadneWeb.watchUi, the backend's menu
// probe, which cvcgl_ariadne_shell_apps reads natively). Apps › Counter and Apps › JSON feed open
// the two applications; Apps › Counter › Add one makes Counter's count 1; Windows › Feed, in JSON
// feed's group, gives Feed the keys, and Windows › Count, in Counter's, raises Count over it.
const SHELL_KEYS = ['shell.catalog', 'shell.apps.counter.status', 'shell.apps.json_feed.status',
                    'includes.counter.count'];
async function driveShell(page) {
  const lines = [];
  let last = null; // the UI as last read, for a step that fails
  const ui = async () => {
    const u = JSON.parse(
        (await page.evaluate('JSON.stringify(window.ariadneWeb && ariadneWeb.ui || null)')) ||
        'null');
    if (u) last = u;
    return u;
  };
  // The UI once a frame after `after` is in and done(it) holds; null after ms.
  const until = async (done, ms, after = 0) => {
    for (const end = Date.now() + ms; Date.now() < end; await sleep(50)) {
      const u = await ui();
      if (u && u.frame > after && done(u)) return u;
    }
    return null;
  };
  const frames = async n => {
    const u = await ui();
    await until(x => x.frame >= (u ? u.frame : 0) + n, 10000);
  };
  const canvas = JSON.parse(await page.evaluate(
      'JSON.stringify(document.getElementById("canvas").getBoundingClientRect())'));
  // Where the last frame drew a menu title or item labelled `label` (its ImGui id, after ##, left
  // off): the middle of its rect, in CSS px over the page; null where it drew none.
  const at = (u, label) => {
    const m = u.menus.filter(x => x.label.split('##')[0] === label).pop();
    if (!m || !(u.display[0] > 0 && u.display[1] > 0)) return null;
    const sx = canvas.width / u.display[0], sy = canvas.height / u.display[1];
    return {x: canvas.left + (m.rect[0] + m.rect[2]) / 2 * sx,
            y: canvas.top + (m.rect[1] + m.rect[3]) / 2 * sy};
  };
  // A click on `label` as the page's mouse: there, pressed, released, a few frames apart, as ImGui
  // takes one event a frame. False when no frame in 10 s drew it.
  const click = async label => {
    const u = await until(x => !!at(x, label), 10000);
    if (!u) return false;
    const {x, y} = at(u, label);
    await page.mouse({type: 'mouseMoved', x, y});
    await frames(2);
    await page.mouse({type: 'mousePressed', x, y, button: 'left', buttons: 1, clickCount: 1});
    await frames(2);
    await page.mouse({type: 'mouseReleased', x, y, button: 'left', buttons: 0, clickCount: 1});
    await frames(3);
    return true;
  };
  const pick = async (...labels) => {
    for (const l of labels)
      if (!await click(l)) return `${labels.join(' › ')}: no frame drew "${l}"`;
    return '';
  };
  const value = (u, key) => u && u.state ? u.state[key] : undefined;
  const step = (ok, what, why = '') => {
    lines.push(`${ok ? 'ok  ' : 'FAIL'} ${what}${ok || !why ? '' : ` (${why})`}`);
    return ok;
  };
  const failed = () => {
    if (last) {
      lines.push(`  the last frame (${last.frame}): focus "${last.focus}", state ` +
                 JSON.stringify(last.state));
      lines.push('  its menus: ' + last.menus.map(m => JSON.stringify(m.label)).join(' '));
    }
    return {ok: false, lines};
  };
  const isWindow = (title, u) => !!u && u.focus.split('###')[0] === title;

  await page.evaluate(`ariadneWeb.watchUi(${JSON.stringify(SHELL_KEYS)})`);
  if (!step(!!await until(u => value(u, 'shell.catalog') === '2', 60000),
            'the shell reads its catalog of two'))
    return failed();
  let why = await pick('Apps', 'Counter');
  if (!step(!why && !!await until(u => value(u, 'shell.apps.counter.status') === 'open' &&
                                       value(u, 'includes.counter.count') === '0', 60000),
            'Apps › Counter opens Counter, its count 0', why))
    return failed();
  why = await pick('Apps', 'JSON feed');
  if (!step(!why && !!await until(u => value(u, 'shell.apps.json_feed.status') === 'open', 60000),
            'Apps › JSON feed opens JSON feed', why))
    return failed();
  why = await pick('Apps', 'Counter', 'Add one');
  if (!step(!why && !!await until(u => value(u, 'includes.counter.count') === '1', 10000),
            'Apps › Counter › Add one makes the count 1', why))
    return failed();
  why = await pick('Windows', 'Feed');
  if (!step(!why && !!await until(u => isWindow('Feed', u), 10000),
            'Windows › Feed (JSON feed\'s group) gives Feed the keys', why))
    return failed();
  why = await pick('Windows', 'Count');
  if (!step(!why && !!await until(u => isWindow('Count', u), 10000),
            'Windows › Count (Counter\'s group) raises Count: it has the keys', why))
    return failed();
  return {ok: true, lines};
}
cases.push({
  name: 'the shell\'s Apps › Counter › Add one and Windows › Count, clicked (SH19)',
  url: `${ORIGIN}/apps/shell/`,
  check: v => v.state === 'running',
  drive: driveShell,
});

// The browser gate. NO_JSPI runs before the page's own script, as a browser without JSPI would
// be; IPHONE and IPAD make it Chrome on an iPhone, and Safari on an iPad (whose user agent is a
// Mac's). The page must name what it needs and load nothing of the module: neither its .js nor its
// .wasm (nor ariglx-web's python312.zip).
const NO_JSPI = 'delete WebAssembly.Suspending;';
// ari.html's pictures in pixels: every 50 ms, whether xterm.js's image layer has the picture. Once
// it first has, a sample without it is a draw the picture was missing from.
// It also keeps the picture's bounds (w x h, the opaque pixels' box).
const PIXELS = 'window.__pixels = {shown: 0, missing: 0, px: 0, w: 0, h: 0}; setInterval(() => {' +
  ' const c = document.querySelector(".xterm-image-layer"); if (!c || !c.width) return;' +
  ' const d = c.getContext("2d").getImageData(0, 0, c.width, c.height).data; let n = 0;' +
  ' let x0 = c.width, y0 = c.height, x1 = -1, y1 = -1;' +
  ' for (let i = 3, k = 0; i < d.length; i += 4, ++k) if (d[i]) {' +
  '   ++n; const x = k % c.width, y = (k - x) / c.width;' +
  '   if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }' +
  ' const p = window.__pixels;' +
  ' if (n) { ++p.shown; p.px = n; p.w = x1 - x0 + 1; p.h = y1 - y0 + 1; }' +
  ' else if (p.shown) ++p.missing;' +
  '}, 50);';
// Two seconds of the picture with no sample missing it.
const steady = p => !!p && p.shown >= 40 && p.missing === 0;
// checker.png is square, and so is its picture, to within whole cells: its rows follow the cell
// the page measures (--cell-size). Without it ari took 8 x 16, and on a 7 x 17 cell a picture was a
// fifth too tall.
const square = p => !!p && p.h > 0 && Math.abs(p.w / p.h - 1) < 0.08;
// xterm.js's image addon decodes an iTerm2 picture with createImageBitmap, and xterm.js parses
// nothing more of that write until it resolves. SLOW_DECODE makes each decode take 150 ms, longer
// than a frame, so a render due in the meantime would always land in that wait.
const SLOW_DECODE = 'const decode = window.createImageBitmap.bind(window);' +
  ' window.createImageBitmap = (...a) =>' +
  ' new Promise(r => setTimeout(r, 150)).then(() => decode(...a));';
const asAgent = (ua, touch) =>
  `Object.defineProperty(Navigator.prototype, 'userAgent', {get: () => ${JSON.stringify(ua)}});` +
  `Object.defineProperty(Navigator.prototype, 'maxTouchPoints', {get: () => ${touch}});`;
const IPHONE = asAgent('Mozilla/5.0 (iPhone; CPU iPhone OS 18_5 like Mac OS X) ' +
                       'AppleWebKit/605.1.15 (KHTML, like Gecko) CriOS/138.0.7204.156 ' +
                       'Mobile/15E148 Safari/604.1', 5);
const IPAD = asAgent('Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 ' +
                     '(KHTML, like Gecko) Version/18.5 Safari/605.1.15', 5);
const needsText = v => (v.needs || []).join('\n');
const namesBrowsers = v => v.state === 'unsupported' && /Chrome 137/.test(needsText(v)) &&
                           /Firefox 153/.test(needsText(v)) && /Safari 27/.test(needsText(v));
const namesIos = v => namesBrowsers(v) && /iOS 27/.test(needsText(v));
const loadedNothing = () => !requested.some(p => /\.(wasm|zip)$|\/(arigl|ariglx|ari)\.js$/.test(p));
cases.push(
  {
    name: 'without JSPI the page names the browsers it needs and loads nothing of the module',
    url: `${ORIGIN}/apps/app/?src=main.ari`,
    inject: NO_JSPI,
    before: () => { requested = []; },
    check: v => namesBrowsers(v) && !/iOS 27/.test(needsText(v)) &&
                /needs a newer browser/.test(v.status) && loadedNothing(),
  },
  {
    name: 'without JSPI on an iPhone, in Chrome, the page asks for iOS 27',
    url: `${ORIGIN}/apps/app/?src=main.ari`,
    inject: IPHONE + NO_JSPI,
    before: () => { requested = []; },
    check: v => namesIos(v) && loadedNothing(),
  });

// The page's file picker, handed a File by the test (a headless page has no one to choose it), and
// what the page writes to the console (Module.print).
const PICK = `(() => {
window.__out = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
HTMLInputElement.prototype.click = function() {
  if (this.type !== 'file') return;
  const dt = new DataTransfer();
  dt.items.add(new File([new Uint8Array(${JSON.stringify(PICKED)})], 'photo.bin',
                        {type: 'application/octet-stream'}));
  this.files = dt.files;
  setTimeout(() => this.dispatchEvent(new Event('change')), 50);
};
})();`;
const sent = line => /upload: photo\.bin 5000 of 5000 done (#t|true)/.test(line);
const uploadedAll = () =>
  uploaded.length === PICKED.length && PICKED.every((b, i) => uploaded[i] === b);
cases.push({
  name: 'a picked file goes to the page\'s origin in chunks',
  url: `${ORIGIN}/apps/cfg/?src=upload.ari`,
  inject: PICK,
  before: () => { uploaded = Buffer.alloc(0); },
  check: v => v.state === 'running' && v.out.some(sent) && uploadedAll(),
});

// (data-open) of a picked file (docs/ARIADNE.md §5.17): the page's picker is handed a 2x2x2 RawIV
// of bytes, which open.ari opens into a dataset. The page reads the File a slice at a time: from
// its event loop in the single-threaded page, from a worker that waits for the page in the
// threaded one.
const OPEN = `(() => {
window.__out = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
const n = 8, buf = new ArrayBuffer(68 + n), v = new DataView(buf);
let o = 0;
const f = x => { v.setFloat32(o, x, false); o += 4; };
const u = x => { v.setUint32(o, x, false); o += 4; };
f(0); f(0); f(0); f(1); f(1); f(1);  // the extent
u(n); u(1);                          // vertices, cells
u(2); u(2); u(2);                    // the dimensions
f(0); f(0); f(0); f(1); f(1); f(1);  // the origin, the span
new Uint8Array(buf, 68).set([0, 30, 60, 90, 120, 150, 180, 210]);
HTMLInputElement.prototype.click = function() {
  if (this.type !== 'file') return;
  const dt = new DataTransfer();
  dt.items.add(new File([buf], 'ct.rawiv', {type: 'application/octet-stream'}));
  this.files = dt.files;
  setTimeout(() => this.dispatchEvent(new Event('change')), 50);
};
})();`;
cases.push({
  name: 'a picked volume opens into a dataset (data-open)',
  url: `${ORIGIN}/apps/app/?src=open.ari`,
  inject: OPEN,
  // The page's print quotes a string (`"open: ..."`), so the line is matched within, as the upload
  // case's is.
  check: v => v.state === 'running' &&
              v.out.some(l => /open: picked:1\/ct\.rawiv ready as volume/.test(l)),
});

// The orthoslicer (arigl only, not ariglx-web's lean tier): volume_slice planes over a signed
// distance field and a slice view down the axis a key names, whose document prints one line once
// its planes are up and the view's camera looks down y. What the page prints is captured as the
// upload case captures it.
if (!PYTHON) {
  const LOGGED = `(() => {
window.__out = [];
const log = console.log;
console.log = function(...a) { window.__out.push(a.join(' ')); return log.apply(this, a); };
})();`;
  cases.push({
    name: 'volume_slice planes and a slice view run (the orthoslicer)',
    url: `${ORIGIN}/apps/app/?src=orthoslicer.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /orthoslicer: 32 planes, slice view down y/.test(l)),
  });
  // The volume_grid component (VolumeGridRover) over a volume_grid node: its document clicks once,
  // as a slice view writes a pick, and prints a line once the node has marked the voxel.
  cases.push({
    name: 'a volume_grid node and its component run and mark a point (VolumeGridRover)',
    url: `${ORIGIN}/apps/app/?src=volume_grid.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /volume_grid: 32 32 32, slice view down y, added \(10, 15, 12\) to seeds/.test(l)),
  });
  // The volume_grid's Segmentation tab (P9): its document marks a seed by a pick, then runs the
  // grid's `segment` request, segmented and surfaced as a sliced task on the single-threaded page;
  // it prints the node's status once the run is done.
  cases.push({
    name: 'a volume_grid segments its volume and surfaces the class (VolumeGridRover\'s Segmentation tab)',
    url: `${ORIGIN}/apps/app/?src=volume_grid_segment.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /volume_grid segment: segmented: 1 classes, [1-9]\d* voxels labelled, 1 surfaces \([1-9]\d* triangles\)/.test(l)),
  });
  // The volume filters (VOLROVER-TEXMOL-APPS-ROADMAP.md V0): the volume_filters component runs
  // contrast enhancement, anisotropic diffusion and GDTV on the bunny's field in turn, each a
  // sliced task on the page, each result put back as the dataset's volume (rev 1 made, then 2, 3,
  // 4); it prints one line once the last is back. Its `vf:` lines say where a failing run stopped.
  const filtersDone = v => v.state === 'running' && v.warnings.length === 0 &&
      v.out.some(l => /volume_filters: contrast, anisotropic and gdtv applied, rev 4; gdtv: 32 x 32 x 32 voxels/.test(l));
  cases.push({
    name: 'the volume filters run contrast, anisotropic and GDTV jobs and put each back (VolumeRover2\'s Tools)',
    url: `${ORIGIN}/apps/app/?src=volume_filters.ari`,
    inject: LOGGED,
    check: filtersDone,
    report: v => filtersDone(v) ? [] : [
      ...v.warnings.map(w => 'warning: ' + w),
      ...(v.warning ? ['page warning: ' + v.warning] : []),
      ...v.out.slice(-12).map(l => 'out: ' + l),
    ],
  });
  // The volume_grid's contours (P10): its document traces the bunny's field on every other plane,
  // the tiler tiles the curves as a sliced task on the page, then three clicks draw a curve and a
  // fourth closes it; it prints one line once the tile is done and the curve closed. Its `vgc:`
  // lines (step | dims | tile | bunny's triangles | status) say where a failing run stopped.
  const contoursDone = v => v.state === 'running' && v.warnings.length === 0 &&
      v.out.some(l => /volume_grid_contours: 32 32 32, tiled 1 object: [1-9][0-9]* triangles, closed a curve of drawn on z = 16/.test(l));
  cases.push({
    name: 'a volume_grid traces, tiles and draws contours (VolumeGridRover)',
    url: `${ORIGIN}/apps/app/?src=volume_grid_contours.ari`,
    inject: LOGGED,
    check: contoursDone,
    report: v => contoursDone(v) ? [] : [
      ...v.warnings.map(w => 'warning: ' + w),
      ...(v.warning ? ['page warning: ' + v.warning] : []),
      ...v.out.slice(-12).map(l => 'out: ' + l),
    ],
  });
  // mesh_lab's skeleton (P2): the bunny decimated, then skeletonized a slice at a time on the
  // single-threaded page; its document prints the counts once the skeleton is drawn (or the error,
  // which fails the case: a page built without Shewchuk's predicates, say).
  cases.push({
    name: 'a mesh_lab skeleton runs on the page (the skeleton lab)',
    url: `${ORIGIN}/apps/app/?src=skeleton.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /skeleton: [1-9]\d* strands, \d+ sheets \(done: /.test(l)),
  });
  // The skeleton of a molecule: mesh_lab makes PDB entry 1GRL's surface (its blur map's isosurface,
  // cvc::mol), decimates it and skeletonizes it on the single-threaded page; its document prints
  // the counts once the skeleton is drawn (or the error, which fails the case).
  cases.push({
    name: 'a mesh_lab skeleton of a PDB molecule runs on the page',
    url: `${ORIGIN}/apps/mol/?src=molecule.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /molecule skeleton: [1-9]\d* strands, \d+ sheets \(done: /.test(l)),
  });
  // The `molecule` node type (M0b) on the same file, loaded as app data: a cartoon and
  // ball-and-stick, each built as a sliced job on the single-threaded page. WebGL 2 has no geometry
  // shaders, so the page draws tessellated spheres, never impostors. Its document prints one line
  // once both are drawn, and every 300 ticks until then each node's status, which the report shows
  // when the case fails. A sliced job gets a few milliseconds a frame, so the case allows the two
  // builds 60 s. The line ends with the ball-and-stick build's status, its counts once it is done
  // (a failed build's error otherwise).
  const moleculeDrawn = v => v.state === 'running' && v.warnings.length === 0 &&
      v.out.some(l => /molecule view: 4186 atoms, ([1-9]\d*) bonds, 518 residues \(mesh spheres; 4186 atoms, \1 bonds\)/.test(l));
  cases.push({
    name: 'molecule nodes draw a PDB molecule as a cartoon and as ball-and-stick on the page',
    url: `${ORIGIN}/apps/mol/?src=molecule_nodes.ari`,
    inject: LOGGED,
    graceMs: 60000,
    check: moleculeDrawn,
    report: v => moleculeDrawn(v) ? [] : [
      ...v.warnings.map(w => 'warning: ' + w),
      ...(v.warning ? ['page warning: ' + v.warning] : []),
      ...v.out.slice(-12).map(l => 'out: ' + l),
    ],
  });
  // The tight_cocone component (V1): the app makes a dataset of the embedded bunny, decimated; the
  // component runs cocone.tight on its points a slice at a time on the single-threaded page and
  // puts the surface back in the dataset, where the scene draws it; the document prints one line
  // once it is in (or the error, which fails the case).
  cases.push({
    name: 'the tight_cocone component makes a surface through a point set the app holds (Tight Cocone)',
    url: `${ORIGIN}/apps/app/?src=tight_cocone.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /tight_cocone: [1-9]\d* triangles over [1-9]\d* points \(done: /.test(l)),
  });
  // The pocket_tunnel and secondary_structures components (T5b): the app makes PDB entry 1GRL's
  // surface (cvcGL's mesh generator on the PDB file /apps/mol/ preloads); both components run on it
  // a slice at a time on the single-threaded page and put their results back in the dataset, where
  // the scene draws them; the document prints one line once both are in (or an error, which fails
  // the case). Two runs on one thread take a while, so the case allows them 90 s.
  cases.push({
    name: "the pocket_tunnel and secondary_structures components run on a PDB molecule's surface",
    url: `${ORIGIN}/apps/mol/?src=protein_features.ari`,
    inject: LOGGED,
    graceMs: 90000,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /protein features: \d+ tunnels, \d+ pockets \(done: .*\); \d+ helices, \d+ sheets \(done: /.test(l)),
  });
  // The contour tiler (arigl only, as the orthoslicer): a contour_lab node reads a Reconstruct
  // series the page config preloads and tiles it as a sliced task on the page's scheduler; the
  // document prints one line once its three surfaces are up.
  cases.push({
    name: 'a contour_lab node tiles a Reconstruct series (the contour tiler)',
    url: `${ORIGIN}/apps/tiler/?src=contour_tiler.ari`,
    inject: LOGGED,
    check: v => v.state === 'running' && v.warnings.length === 0 &&
                v.out.some(l => /contour_tiler: 3 surfaces, [1-9][0-9]* triangles/.test(l)),
  });
}

// ari's terminal page, when the package has it: the same set in the FTXUI backend.
if (fs.existsSync(path.join(WEB, 'ari.html'))) {
  const shows = v => /from lib\/panel\.ari/.test(v.text) && /from shared\/note\.ari/.test(v.text);
  cases.push(
    {
      name: 'ari: a same-origin document set loads and draws in the terminal',
      url: `${ORIGIN}/apps/app/ari.html?src=main.ari`,
      check: v => v.state === 'running' && shows(v) && /Agents/.test(v.text) &&
                  !v.log.some(l => /could not be resolved|unknown unit/.test(l)),
    },
    {
      name: 'ari: the default document is main.ari',
      url: `${ORIGIN}/apps/app/ari.html`,
      check: v => v.state === 'running' && shows(v),
    },
    {
      name: 'ari: a config\'s --net and {origin} in its arguments',
      url: `${ORIGIN}/apps/cfg/ari.html`,
      check: v => v.state === 'running' && shows(v) && v.text.includes(`instance: ${ORIGIN}`),
    },
    {
      name: 'ari: a warning while the document runs, in the header, stderr and the terminal',
      url: `${ORIGIN}/apps/app/ari.html?src=warns.ari`,
      check: v => v.state === 'running' &&
                  v.warnings.some(w => /failed: ValueError: live in the page/.test(w)) &&
                  /^warning: on_tick: resident/.test(v.status) &&
                  v.log.some(l => /^ari: warning: on_tick: resident .* live in the page/.test(l)) &&
                  /ari: warning: on_tick: resident/.test(v.text),
    },
    {
      name: 'ari: a cross-origin src is refused, and the terminal says why',
      url: `${ORIGIN}/apps/app/ari.html?src=` +
           encodeURIComponent(`http://localhost:${PORT}/apps/app/main.ari`),
      check: v => v.state === 'failed' && /not this page's origin/.test(v.text),
    },
    {
      name: 'ari: without JSPI the page names the browsers it needs, in place of the terminal',
      url: `${ORIGIN}/apps/app/ari.html?src=main.ari`,
      inject: NO_JSPI,
      before: () => { requested = []; },
      check: v => namesBrowsers(v) && !/iOS 27/.test(needsText(v)) &&
                  v.text === needsText(v) && loadedNothing(),
    },
    {
      name: 'ari: without JSPI on an iPad (a Mac\'s user agent and touch), it asks for iOS 27',
      url: `${ORIGIN}/apps/app/ari.html?src=main.ari`,
      inject: IPAD + NO_JSPI,
      before: () => { requested = []; },
      check: v => namesIos(v) && loadedNothing(),
    },
    {
      name: 'ari: a picked file goes to the page\'s origin in chunks',
      url: `${ORIGIN}/apps/cfg/ari.html?src=upload.ari`,
      inject: PICK,
      before: () => { uploaded = Buffer.alloc(0); },
      check: v => v.state === 'running' && sent(v.text) && uploadedAll(),
    },
    // A frame with pictures is a synchronized update the page writes in one piece. Written apart,
    // the next frame's repaint (pixels.ari ticks, so every frame repaints) covered the pictures
    // before xterm.js drew them: the picture was missing from most draws, or all of them.
    {
      name: 'ari: a config asking for iTerm2 pictures gets them in pixels, every draw, in shape',
      url: `${ORIGIN}/apps/pix/ari.html`,
      inject: PIXELS,
      check: v => v.state === 'running' && /pixels: a picture/.test(v.text) && steady(v.pixels) &&
                  square(v.pixels),
      report: v => [`image layer: ${JSON.stringify(v.pixels)}`],
    },
    // While xterm.js waits for a picture's decode, a render that was already due (the last
    // write's) draws the repaint, which dropped the old picture's cells, without the new picture.
    // That happened now and then on a CI runner (2 of 304 samples). The page writes the next frame
    // only once xterm.js has drawn the last, so nothing is due during the wait, however long the
    // decode takes.
    {
      name: 'ari: iTerm2 pictures show every draw when each takes longer than a frame to decode',
      url: `${ORIGIN}/apps/pix/ari.html`,
      inject: PIXELS + SLOW_DECODE,
      check: v => v.state === 'running' && /pixels: a picture/.test(v.text) && steady(v.pixels),
      report: v => [`image layer: ${JSON.stringify(v.pixels)}`],
    },
    {
      name: 'ari: a config asking for Sixel pictures gets them, cut to the measured cell size',
      url: `${ORIGIN}/apps/pixsixel/ari.html`,
      inject: PIXELS,
      check: v => v.state === 'running' && /pixels: a picture/.test(v.text) && steady(v.pixels) &&
                  square(v.pixels),
      report: v => [`image layer: ${JSON.stringify(v.pixels)}`],
    });
}
// ariglx-web's Python, with --pydocs: what the native ariglx ctests check, in the page.
if (PYDOCS) {
  cases.push(
    {
      name: 'ariglx: a python: block with numpy and pycvc_gl runs at load',
      url: `${ORIGIN}/apps/py/?src=numpy.ari`,
      check: v => v.state === 'running' &&
                  v.log.some(l => /^ariglx-web: numpy \S+ sum 10, poisson \[/.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: numpy /.test(l)),
    },
    {
      name: 'ariglx: xml.parsers.expat and hashlib\'s SHA-2 run in the page',
      url: `${ORIGIN}/apps/py/?src=stdlib.ari`,
      check: v => v.state === 'running' && v.log.some(l =>
                    /^ariglx-web: expat a,b,c, sha256 ba7816bf8f01cfea, seeded draw \d+$/.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: expat /.test(l)),
    },
    {
      name: 'ariglx: the py_console component runs a cell in the page',
      url: `${ORIGIN}/apps/py/?src=console.ari`,
      check: v => v.state === 'running' && v.log.some(l =>
                    /^ariglx-web: console >>> print\('hello from the page'\)\|\.\.\. 6 \* 7\|/.test(l) &&
                    /\|hello from the page\|42$/.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: console /.test(l)),
    },
    {
      // libcvc's C++ CoPH from Python in the page (pycvc.NavCophFleet), a few ticks at a time.
      name: 'ariglx: CoPH\'s crossing runs natively in the page',
      url: `${ORIGIN}/apps/py/?src=coph.ari`,
      check: v => v.state === 'running' && v.log.some(l =>
                    /^ariglx-web: coph 121 ticks, [1-9]\d* sent, [1-9]\d* delivered; agent 0 version \d+ residual [^;]*; \d+ ms$/
                        .test(l)),
      report: v => v.log.filter(l => /^ariglx-web: coph /.test(l)),
    },
    {
      name: 'ariglx: a Python program in place of the document',
      url: `${ORIGIN}/apps/pyprog/`,
      check: v => v.state === 'running' &&
                  v.log.some(l => /^program\.py: run\(\) returned 0$/.test(l)) &&
                  v.log.some(l => /^program\.py: result 14, frames 3$/.test(l)),
    },
    {
      name: 'ariglx: a python: block that raises fails the load with its traceback',
      url: `${ORIGIN}/apps/py/?src=python_error.ari`,
      check: v => v.state === 'failed' && v.log.some(l => /ZeroDivisionError/.test(l)) &&
                  /Could not run/.test(v.status),
    });
  // A threaded package (wasm-mt, served --isolated): Python's threads are real threads there, and
  // an async export runs on the app's pool. A single-threaded module cannot start a thread. With
  // too small a worker pool the page hangs in start(), and the case fails on its timeout.
  if (ISOLATED)
    cases.push({
      name: 'ariglx (wasm-mt): Python threads, and an async export on the pool',
      url: `${ORIGIN}/apps/py/?src=threads.ari`,
      check: v => v.state === 'running' && v.log.some(l =>
                    /^ariglx-web: threads 4 joined \(linalg, random\), async off the main thread True$/
                        .test(l)),
      report: v => v.log.filter(l => /^ariglx-web: threads /.test(l)),
    });
  // The full tier: vtk-python linked in, its vtkmodules in the zip (a stored zip names its files
  // in the clear).
  const pyzip = fs.readFileSync(path.join(WEB, 'python312.zip'));
  if (pyzip.includes('vtkmodules/__init__.py'))
    cases.push({
      name: 'ariglx (full tier): a python: block runs a VTK pipeline through vtkmodules',
      url: `${ORIGIN}/apps/py/?src=vtk.ari`,
      check: v => v.state === 'running' &&
                  v.log.some(l => /^ariglx-web: vtkmodules vtkObject, sphere points \d+$/.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: vtkmodules /.test(l)),
    });
  // Pillow, when the deps prefix had cvcpkg's pillow-cp312 for wasm: its extensions linked in from
  // its inittab manifest, its PIL package in the zip. With --expect-pil the case runs on a zip
  // without PIL too, and fails there on the import.
  const pilReport = new RegExp('^ariglx-web: PIL \\S+ features zlib,jpg,libtiff,freetype2,webp, ' +
                               'round-trips PNG,JPEG,TIFF,WEBP, array \\(8, 8, 3\\)$');
  const pilInZip = pyzip.includes('PIL/__init__.py');
  if (EXPECT_PIL && !pilInZip)
    console.error('--expect-pil: python312.zip has no PIL/__init__.py, so the Pillow case fails');
  if (EXPECT_PIL || pilInZip)
    cases.push({
      name: 'ariglx: Pillow decodes, encodes and draws text in the page',
      url: `${ORIGIN}/apps/py/?src=pillow.ari`,
      check: v => v.state === 'running' && v.log.some(l => pilReport.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: PIL /.test(l)),
    });
}
// ariglx-web's WebAssembly guests, with --wasmdocs: what the native arix_wasm_block ctest checks,
// in the page, and a guest the page can only compile asynchronously.
if (WASMDOCS) {
  const guestReport = new RegExp('^ariglx-web: wasm booted yes, init early, echo 1 a, nap 7, ' +
                                 'boom trapped, spin done$');
  const bigReport = /^ariglx-web: wasm big guest booted yes, echo 2 b, get-x big$/;
  cases.push(
    {
      name: 'ariglx: a wasm: block\'s guest is fetched, called, paused and trapped in the page',
      url: `${ORIGIN}/apps/wasm/?src=guest.ari`,
      check: v => v.state === 'running' && v.log.some(l => /2 file\(s\) from/.test(l)) &&
                  v.log.some(l => guestReport.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: wasm /.test(l)),
    },
    {
      name: 'ariglx: a guest over Chrome\'s 8 MB is compiled and instantiated asynchronously',
      url: `${ORIGIN}/apps/wasm/?src=big.ari`,
      check: v => v.state === 'running' && v.log.some(l => bigReport.test(l)),
      report: v => v.log.filter(l => /^ariglx-web: wasm /.test(l)),
    });
}
// The tvision desktop's page, when the package has it (cvcpkg's tvision wasm in the deps).
if (fs.existsSync(path.join(WEB, 'ari_tvision.html'))) {
  cases.push({
    name: 'ari_tvision: the same set on the tvision desktop',
    url: `${ORIGIN}/apps/app/ari_tvision.html?src=main.ari`,
    check: v => v.state === 'running' && /from lib\/panel\.ari/.test(v.text) &&
                /from shared\/note\.ari/.test(v.text),
  });
}

// Run one case in a page of its own and print what it did. A case whose page's renderer died is
// marked RETRY instead of FAIL when it will be run again.
async function runCase(c, mayRetry) {
  if (c.before) c.before();
  served = [];
  caseStart = Date.now();
  const page = await openPage(c.url, c.inject);
  const v = await settle(page, ISOLATED ? x => x.isolated && c.check(x) : c.check, c.graceMs);
  let ok = !!(v && c.check(v) && v.csp.length === 0 && (!ISOLATED || v.isolated));
  // A case that drives the page once it runs: its steps, each ok or FAIL.
  const driven = ok && c.drive ? await c.drive(page) : null;
  if (driven) ok = driven.ok && (await page.evaluate('window.__csp.length')) === 0;
  const took = v && v.runningMs ? `, running after ${(v.runningMs / 1000).toFixed(1)} s` : '';
  const word = ok ? 'PASS' : v && v.crash && mayRetry ? 'RETRY' : 'FAIL';
  console.log(`${word}  ${c.name}  [${v ? v.state : 'no state'}${took}]`);
  if (driven) for (const l of driven.lines) console.log('  ' + l);
  if (c.report && v) for (const l of c.report(v)) console.log('  ' + l);
  if (ISOLATED && v && v.isolated === false)
    console.log(`  not cross-origin isolated (SharedArrayBuffer: ${v.sab})`);
  if (v && v.state === 'timeout')
    console.log('  the page never reported its state (a blocked main thread, or no ariadneWeb)');
  if (v && v.crash) {
    const {crash} = v;
    // On Linux and macOS a process a signal ended has code 128 + the signal (139: SIGSEGV).
    const n = process.platform !== 'win32' && crash.errorCode > 128 ? crash.errorCode - 128 : 0;
    const signal = (Object.entries(os.constants.signals).find(([, s]) => s === n) || [])[0];
    const how = `${crash.status || 'no status'}, code ${crash.errorCode}` +
                (signal ? ` = ${signal}` : '');
    const when = !crash.was ? 'before the page reported its state' :
        `the page ${crash.was === 'loading' ? 'still loading' : crash.was}`;
    console.log(`  the page's renderer died ${(crash.in / 1000).toFixed(1)} s in (${how}), ` +
                when + (mayRetry ? '; the case runs once more, in a fresh Chrome' : ''));
  }
  if (v && v.hung) {
    console.log(`  HUNG: the page gave no answer from ${(v.hung.silentFrom / 1000).toFixed(1)} s ` +
                `in${v.answering ? ', then answered again' : ' to the end'}; Chrome's processes ` +
                `${HUNG_MS / 1000} s after its last answer:`);
    for (const l of v.hung.report) console.log('  ~ ' + l);
    if (v.hung.atEnd) {
      console.log('  and at the end:');
      for (const l of v.hung.atEnd) console.log('  ~ ' + l);
    }
  }
  if (SHOTS && !(v && v.crash)) {
    await new Promise(r => setTimeout(r, 3000)); // a few frames past the load
    fs.mkdirSync(SHOTS, {recursive: true});
    if (!await page.screenshot(path.join(SHOTS, `${cases.indexOf(c) + 1}.png`)))
      console.log('  no screenshot: the page did not give one');
  }
  if (!ok && v) {
    console.log('  status: ' + v.status);
    for (const x of v.csp) console.log('  CSP violation: ' + x);
    for (const l of v.log.slice(-25)) console.log('  | ' + l);
    if (v.text) for (const l of v.text.split('\n').filter(x => x.trim()).slice(-25)) console.log('  > ' + l);
    // What the page did as DevTools saw it, what it asked the server for, and what Chrome said,
    // in ms from the case's start.
    console.log('  the page, from DevTools:');
    for (const l of page.events.slice(-40)) console.log('  : ' + l);
    console.log('  the server:');
    for (const r of served)
      console.log(`  - ${String(r.at).padStart(6)} ms  ${r.status} ${r.path} ${r.end || 'open'}`);
    const said = chrome.stderr.filter(([t]) => t >= caseStart);
    if (said.length) console.log('  Chrome said:');
    for (const [t, l] of said.slice(-40))
      console.log(`  ! ${String(t - caseStart).padStart(6)} ms  ${l.slice(0, 300)}`);
  }
  await page.close();
  return {ok, v};
}

// Now and then a renderer of this headless Chrome died of a SIGSEGV about a second into a page
// that loads ariglx's module (the build with Python), in about one run in ten, with nothing on
// stderr but the crash handler's: Chrome 158-159's heap profiler scanning past the top of the
// page's JSPI stack (see startChrome). Chrome draws which of its sessions profile, so a Chrome
// that had one death had more and the next was as healthy as any. startChrome turns on Chrome's
// guard against it. For a Chrome that does not know that switch, or a renderer that dies of
// something else, a case whose renderer died is run once more in a fresh Chrome, and the run
// says so (an Actions warning in CI); a second death fails it.
let failures = 0;
const reran = [];
for (const c of cases) {
  let r = await runCase(c, true);
  if (!r.ok && r.v && r.v.crash) {
    await closeChrome(chrome);
    chrome = await startChrome();
    r = await runCase(c, false);
    if (r.ok) reran.push(c.name);
  }
  if (!r.ok) failures++;
}

await closeChrome(chrome);
server.close();
if (mountedRelay.proc) mountedRelay.proc.kill();
if (hiddenRelay.proc) hiddenRelay.proc.kill();
if (reran.length) {
  const said = `${reran.length} case(s) passed only on a second try, in a fresh Chrome, after ` +
               `their page's renderer died: ${reran.join('; ')}`;
  console.log(said);
  if (process.env.GITHUB_ACTIONS) console.log(`::warning title=arigl_web_smoke::${said}`);
}
console.log(failures ? `${failures} of ${cases.length} failed` : `all ${cases.length} passed`);
process.exit(failures ? 1 : 0);

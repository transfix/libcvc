// arigl_web_links.mjs — media on a relay: link in a real (headless) Chrome (docs/roadmap/
// ARIADNE_CALLS.md §3.2, CR2c): two pages, each a relay: document (links_web.ari, beside this),
// not arigl's conference mode, send the browser's mic and camera with link: "relay" through a
// stock arisrv over its WebSocket, and each gets the other's camera, and the receiver the
// sender's voice, also while either tab is hidden.
//
//   node arigl_web_links.mjs --web <share/arigl-web> --arisrv <arisrv> --chrome <chrome>
//        [--doc links_web.ari] [--seconds 20] [--cases visible,hidden-sender,hidden-receiver]
//        [--out DIR] [--expect] [--gpu]
//
// It runs the relay (arisrv on 127.0.0.1, room ctest) and serves the page with the document as
// main.ari and a page config whose flags are --relay <its WebSocket> --relay-room ctest. Each case
// is a fresh pair of Chrome processes with fake media and fresh names. The sender's mic plays a
// steady 440 Hz tone (a WAV this writes) and the receiver's is silence, which is not sent, so the
// sender's tab plays nothing (an audible tab is spared the browser's background throttling, a
// silent one is not); with --cases visible the receiver's mic is a 660 Hz tone instead, so each
// hears the other. Each page waits for the other's camera (and the voice it should get) on the
// link and prints "links_web <name>: ok"; then the case's condition starts:
//
//   visible          both tabs as they are: each has the other's camera and voice;
//   hidden-sender    the sender's tab behind another tab (no frames, timers about 1 Hz);
//   hidden-receiver  the receiver's tab behind another tab.
//
// Then it records --seconds of what the receiver plays (an AudioWorklet tap on its context, as
// arigl_web_audio.mjs records) and reports HEARD, the share of 5 ms windows at a quarter of the
// tone's level or more. Before CR2c a link's audio was stepped only in frames, which a hidden tab
// draws about once a second. --expect fails (exit 1) when any case has the voice under 90% of the
// time. --out keeps each recording as a WAV. The browsers are muted (--mute-audio). WebGL is
// SwiftShader unless --gpu. Exit status 0 when every case ran (and, with --expect, passed).

import {spawn} from 'node:child_process';
import fs from 'node:fs';
import http from 'node:http';
import net from 'node:net';
import os from 'node:os';
import path from 'node:path';
import {fileURLToPath} from 'node:url';

const argv = process.argv.slice(2);
const opt = (name, dflt) => {
  const i = argv.indexOf(name);
  return i >= 0 ? argv[i + 1] : dflt;
};
const WEB = opt('--web'), ARISRV = opt('--arisrv'), CHROME = opt('--chrome');
const DOC = opt('--doc', fileURLToPath(new URL('links_web.ari', import.meta.url)));
const SECONDS = Number(opt('--seconds', '20'));
const CASES = opt('--cases', 'visible,hidden-sender,hidden-receiver').split(',');
const OUT = opt('--out');
const EXPECT = argv.includes('--expect');
const GPU = argv.includes('--gpu');
const MIN_HEARD = 90; // percent, for --expect
if (!WEB || !ARISRV || !CHROME) {
  console.error('usage: arigl_web_links.mjs --web DIR --arisrv PATH --chrome PATH [--doc FILE] ' +
                '[--seconds N] [--cases LIST] [--out DIR] [--expect] [--gpu]');
  process.exit(2);
}
const RATE = 48000;
const sleep = ms => new Promise(ok => setTimeout(ok, ms));
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'arigl-web-links-'));
const children = new Set();
const cleanup = () => {
  for (const c of children)
    try { c.kill('SIGKILL'); } catch (e) {}
};
process.on('exit', cleanup);
process.on('SIGINT', () => process.exit(130));

// ── the fake mics: 10 s of 16-bit mono, looped by Chrome (whole periods, so the loop is seamless) ──
function wav(file, samples) {
  const data = Buffer.alloc(samples.length * 2);
  samples.forEach((v, i) => data.writeInt16LE(Math.max(-32767, Math.min(32767, Math.round(v * 32767))), i * 2));
  const h = Buffer.alloc(44);
  h.write('RIFF', 0); h.writeUInt32LE(36 + data.length, 4); h.write('WAVE', 8); h.write('fmt ', 12);
  h.writeUInt32LE(16, 16); h.writeUInt16LE(1, 20); h.writeUInt16LE(1, 22); h.writeUInt32LE(RATE, 24);
  h.writeUInt32LE(RATE * 2, 28); h.writeUInt16LE(2, 32); h.writeUInt16LE(16, 34); h.write('data', 36);
  h.writeUInt32LE(data.length, 40);
  fs.writeFileSync(file, Buffer.concat([h, data]));
}
const tone = hz => Array.from({length: RATE * 10}, (_, i) => 0.3 * Math.sin(2 * Math.PI * hz * i / RATE));
const tone440 = path.join(tmp, 'tone440.wav'), tone660 = path.join(tmp, 'tone660.wav');
const silence = path.join(tmp, 'silence.wav');
wav(tone440, tone(440));
wav(tone660, tone(660));
wav(silence, new Array(RATE * 10).fill(0));

const freePort = () => new Promise(ok => {
  const s = net.createServer();
  s.listen(0, '127.0.0.1', () => { const p = s.address().port; s.close(() => ok(p)); });
});

// ── the relay: stock arisrv, room ctest ──
async function startRelay() {
  const [st, media, ws] = [await freePort(), await freePort(), await freePort()];
  const log = path.join(tmp, 'arisrv.log');
  const fd = fs.openSync(log, 'w');
  const srv = spawn(ARISRV, ['--room', 'ctest', '--state-listen', `127.0.0.1:${st}`,
                             '--media-listen', `127.0.0.1:${media}`, '--ws-listen', `127.0.0.1:${ws}`],
                    {stdio: ['ignore', fd, fd]});
  children.add(srv);
  for (let i = 0; i < 100; i++) {
    if (fs.readFileSync(log, 'utf8').includes('relay up'))
      return {ws, log};
    if (srv.exitCode !== null)
      break;
    await sleep(200);
  }
  throw new Error('arisrv did not come up:\n' + fs.readFileSync(log, 'utf8'));
}

// ── the site: /app/ the page and the document, /test/ the tap ──
const TAP_WORKLET = `
class TestTap extends AudioWorkletProcessor {
  constructor() {
    super();
    this.buf = new Float32Array(sampleRate);
    this.n = 0;
    this.on = false;
    this.port.onmessage = e => {
      if (e.data === 'start') { this.on = true; this.n = 0; }
      else if (e.data === 'stop') { this.flush(); this.on = false; this.port.postMessage('done'); }
    };
  }
  flush() { if (this.n) this.port.postMessage(this.buf.slice(0, this.n)); this.n = 0; }
  process(inputs) {
    if (!this.on) return true;
    const x = inputs[0] && inputs[0].length ? inputs[0][0] : null;
    for (let i = 0; i < 128; i++) {
      this.buf[this.n++] = x ? x[i] : 0;
      if (this.n === this.buf.length) this.flush();
    }
    return true;
  }
}
registerProcessor('test-tap', TestTap);
`;
// Runs in every document before its own scripts: the mic without voice processing, a recording of
// everything any AudioContext plays, and the document's prints (the page's console.log).
const INJECT = `(() => {
  const md = navigator.mediaDevices;
  const plain = c => {
    if (!c || !c.audio) return c;
    const a = typeof c.audio === 'object' ? Object.assign({}, c.audio) : {};
    a.echoCancellation = false; a.noiseSuppression = false; a.autoGainControl = false;
    return Object.assign({}, c, {audio: a});
  };
  if (md && md.getUserMedia) {
    const gum = md.getUserMedia.bind(md);
    md.getUserMedia = c => gum(plain(c));
  }
  const T = window.__tap = {ctxs: [], out: []};
  const log = console.log;
  console.log = function(...a) { T.out.push(a.join(' ')); if (T.out.length > 400) T.out.shift(); return log.apply(this, a); };
  const connect = AudioNode.prototype.connect;
  AudioNode.prototype.connect = function(dest, ...rest) {
    const r = connect.call(this, dest, ...rest);
    if (typeof AudioDestinationNode !== 'undefined' && dest instanceof AudioDestinationNode) {
      const ctx = dest.context;
      let t = T.ctxs.find(c => c.ctx === ctx);
      if (!t) {
        t = {ctx, node: null, pending: [], chunks: [], done: null};
        T.ctxs.push(t);
        ctx.audioWorklet.addModule('/test/tap-worklet.js').then(() => {
          t.node = new AudioWorkletNode(ctx, 'test-tap', {numberOfInputs: 1, numberOfOutputs: 1,
            outputChannelCount: [1], channelCount: 1, channelCountMode: 'explicit'});
          t.node.port.onmessage = e => {
            if (e.data === 'done') { if (t.done) t.done(); }
            else t.chunks.push(e.data);
          };
          connect.call(t.node, ctx.destination);
          for (const n of t.pending) connect.call(n, t.node);
          t.pending = [];
        });
      }
      if (t.node) connect.call(this, t.node); else t.pending.push(this);
    }
    return r;
  };
  T.start = () => { for (const t of T.ctxs) { t.chunks = []; if (t.node) t.node.port.postMessage('start'); } };
  T.take = async () => {
    await Promise.all(T.ctxs.filter(t => t.node).map(t => new Promise(ok => { t.done = ok; t.node.port.postMessage('stop'); })));
    return T.ctxs.map(t => {
      const n = t.chunks.reduce((s, c) => s + c.length, 0);
      const pcm = new Int16Array(n);
      let i = 0;
      for (const c of t.chunks) for (const v of c) pcm[i++] = Math.max(-32767, Math.min(32767, Math.round(v * 32767)));
      let bin = '';
      const u8 = new Uint8Array(pcm.buffer);
      for (let k = 0; k < u8.length; k += 0x8000) bin += String.fromCharCode.apply(null, u8.subarray(k, k + 0x8000));
      return {rate: t.ctx.sampleRate, b64: btoa(bin)};
    });
  };
})();`;

function startSite(relayWs) {
  const files = {};
  for (const f of fs.readdirSync(WEB)) {
    const p = path.join(WEB, f);
    if (fs.statSync(p).isFile())
      files['/app/' + f] = p;
  }
  files['/app/'] = path.join(WEB, 'index.html');
  files['/app/main.ari'] = DOC;
  const config = JSON.stringify({
    title: 'links test', src: 'main.ari', device_identity: true,
    flags: ['--relay', `ws://127.0.0.1:${relayWs}`, '--relay-room', 'ctest']
  });
  const types = {'.html': 'text/html', '.js': 'text/javascript', '.wasm': 'application/wasm',
                 '.css': 'text/css', '.json': 'application/json', '.ari': 'text/plain'};
  const srv = http.createServer((q, r) => {
    const u = q.url.split('?')[0];
    let body = null, type = 'text/plain';
    if (u === '/app/ariadne.config.json') { body = config; type = types['.json']; }
    else if (u === '/test/tap-worklet.js') { body = TAP_WORKLET; type = types['.js']; }
    else if (files[u]) { body = fs.readFileSync(files[u]); type = types[path.extname(files[u])] || type; }
    if (body === null) { r.writeHead(404); return r.end(); }
    r.writeHead(200, {'Content-Type': type, 'Cache-Control': 'no-cache'});
    r.end(body);
  });
  return new Promise(ok => srv.listen(0, '127.0.0.1', () => ok({srv, port: srv.address().port})));
}

// ── Chrome over the DevTools protocol ──
async function launch(name, micWav) {
  const prof = fs.mkdtempSync(path.join(tmp, name + '-'));
  const ch = spawn(CHROME, [
    '--headless=new', '--remote-debugging-port=0', `--user-data-dir=${prof}`, '--no-first-run',
    '--no-default-browser-check', '--use-fake-ui-for-media-stream', '--use-fake-device-for-media-stream',
    `--use-file-for-fake-audio-capture=${micWav}`, '--autoplay-policy=no-user-gesture-required',
    ...(GPU ? ['--enable-gpu', '--ignore-gpu-blocklist', '--use-angle=gl']
            : ['--enable-unsafe-swiftshader', '--use-angle=swiftshader']),
    // Chrome 158-159's renderer SIGSEGV on a JSPI stack: see arigl_web_smoke.mjs's startChrome.
    '--enable-features=StackScanMaxFramePointerToStackEndGap',
    '--window-size=1280,800', '--mute-audio', 'about:blank'
  ], {stdio: ['ignore', 'ignore', 'pipe']});
  children.add(ch);
  const url = await new Promise((ok, no) => {
    let b = '';
    ch.stderr.on('data', d => { b += d; const m = b.match(/ws:\/\/\S+/); if (m) ok(m[0]); });
    ch.on('exit', () => no(new Error(name + ': chrome exited:\n' + b)));
  });
  const ws = new WebSocket(url);
  await new Promise(ok => { ws.onopen = ok; });
  let id = 0;
  const pending = new Map();
  ws.onmessage = e => {
    const m = JSON.parse(e.data);
    if (m.id && pending.has(m.id)) { pending.get(m.id)(m); pending.delete(m.id); }
  };
  const send = (method, params = {}, sessionId) => new Promise(ok => {
    const i = ++id;
    pending.set(i, ok);
    ws.send(JSON.stringify({id: i, method, params, sessionId}));
  });
  const b = {name, send};
  b.open = async (url, inject) => {
    const {result: {targetId}} = await send('Target.createTarget', {url: 'about:blank'});
    const {result: {sessionId}} = await send('Target.attachToTarget', {targetId, flatten: true});
    const t = {targetId, sessionId};
    if (inject)
      await send('Page.addScriptToEvaluateOnNewDocument', {source: inject}, sessionId);
    await send('Page.enable', {}, sessionId);
    if (url)
      await send('Page.navigate', {url}, sessionId);
    t.eval = async expr => {
      const r = await send('Runtime.evaluate', {expression: expr, returnByValue: true, awaitPromise: true}, sessionId);
      if (r.result && r.result.exceptionDetails)
        throw new Error(name + ': ' + JSON.stringify(r.result.exceptionDetails).slice(0, 400));
      return r.result && r.result.result ? r.result.result.value : undefined;
    };
    t.front = () => send('Target.activateTarget', {targetId});
    return t;
  };
  b.quit = () => {
    try { ws.close(); } catch (e) {}
    try { ch.kill('SIGKILL'); } catch (e) {}
    children.delete(ch);
  };
  return b;
}

// ── the analysis (arigl_web_audio.mjs's level measure): the tone's level is the 90th percentile of
// the 5 ms windows' RMS; HEARD is the share of windows at a quarter of it or more; a GAP is a run
// of windows below it. No tone at all (a level under 0.02): heard 0. ──
function analyze(x, rate) {
  const W = Math.round(rate * 0.005);
  const rms = [];
  for (let i = 0; i + W <= x.length; i += W) {
    let s = 0;
    for (let k = 0; k < W; k++) s += x[i + k] * x[i + k];
    rms.push(Math.sqrt(s / W));
  }
  const sorted = rms.slice().sort((a, b) => a - b);
  const level = sorted[Math.floor(sorted.length * 0.9)] || 0;
  const seconds = +(x.length / rate).toFixed(1);
  if (level < 0.02)
    return {seconds, level: +level.toFixed(3), heard: 0, gaps: 0, longest_gap_ms: 0};
  let gaps = 0, run = 0, longest = 0, on = 0;
  for (const v of rms.concat([Infinity])) {
    if (v < 0.25 * level) { run++; continue; }
    if (v !== Infinity) on++;
    if (run > 0) { gaps++; longest = Math.max(longest, run); }
    run = 0;
  }
  return {seconds, level: +level.toFixed(3), heard: +(100 * on / rms.length).toFixed(1), gaps,
          longest_gap_ms: longest * 5};
}

function decode(b64) {
  const buf = Buffer.from(b64, 'base64');
  const x = new Float32Array(buf.length / 2);
  for (let i = 0; i < x.length; i++) x[i] = buf.readInt16LE(i * 2) / 32767;
  return x;
}

// The loudest of a page's contexts' recordings, analyzed.
async function recorded(page) {
  let best = null;
  for (const r of (await page.eval('__tap.take()')) || []) {
    const x = decode(r.b64);
    const a = analyze(x, r.rate);
    if (!best || a.level > best.a.level)
      best = {x, a, rate: r.rate};
  }
  return best;
}

function keepWav(name, best) {
  if (!OUT || !best) return;
  fs.mkdirSync(OUT, {recursive: true});
  const x = best.x;
  const samples = Array.from(x);
  const file = path.join(OUT, name + '.wav');
  const data = Buffer.alloc(samples.length * 2);
  samples.forEach((v, i) => data.writeInt16LE(Math.round(Math.max(-1, Math.min(1, v)) * 32767), i * 2));
  const h = Buffer.alloc(44);
  h.write('RIFF', 0); h.writeUInt32LE(36 + data.length, 4); h.write('WAVE', 8); h.write('fmt ', 12);
  h.writeUInt32LE(16, 16); h.writeUInt16LE(1, 20); h.writeUInt16LE(1, 22); h.writeUInt32LE(best.rate, 24);
  h.writeUInt32LE(best.rate * 2, 28); h.writeUInt16LE(2, 32); h.writeUInt16LE(16, 34); h.write('data', 36);
  h.writeUInt32LE(data.length, 40);
  fs.writeFileSync(file, Buffer.concat([h, data]));
}

// ── one case ──
async function runCase(site, kase, n) {
  const both = kase === 'visible';
  const tx = await launch(`tx${n}`, tone440), rx = await launch(`rx${n}`, both ? tone660 : silence);
  try {
    const sn = `Tx${n}`, rn = `Rx${n}`;
    const url = (me, peer, want) => `http://127.0.0.1:${site.port}/app/?arg=--name&arg=${me}` +
                                     `&arg=--peer&arg=${peer}&arg=--want&arg=${want}`;
    const R = await rx.open(url(rn, sn, 'both'), INJECT);
    const S = await tx.open(url(sn, rn, both ? 'both' : 'camera'), INJECT);
    const outOf = async t => JSON.parse(await t.eval('JSON.stringify((window.__tap && __tap.out) || [])'));
    const logOf = async t => JSON.parse(await t.eval('JSON.stringify((window.ariadneWeb && window.ariadneWeb.log) || [])'));
    // The document's prints: (print S) writes S as a string, quoted ("links_web Rx1: ok, ..."), as
    // native arigl's stdout shows it, so the quotes are taken off.
    const say = async t => (await outOf(t)).map(l => l.replace(/^"(.*)"$/, '$1'))
                                           .filter(l => l.startsWith('links_web '));
    // Each page has what it waits for on the link.
    let ok = {R: false, S: false};
    for (let i = 0; i < 240 && !(ok.R && ok.S); i++) {
      await sleep(500);
      for (const [k, t, me] of [['R', R, rn], ['S', S, sn]]) {
        const lines = await say(t);
        const refused = lines.find(l => /: the (mic|camera): /.test(l));
        if (refused)
          throw new Error(`${kase}: ${refused}`);
        ok[k] = lines.some(l => l.startsWith(`links_web ${me}: ok`));
        if ((await t.eval('window.ariadneWeb && window.ariadneWeb.state')) === 'failed')
          throw new Error(`${kase}: ${me}'s page failed:\n` + (await logOf(t)).slice(-30).join('\n'));
      }
    }
    if (!(ok.R && ok.S)) {
      const tail = async t => [...await say(t), ...(await logOf(t)).slice(-20)].join('\n    ');
      throw new Error(`${kase}: no media on the link (rx ${ok.R ? 'ok' : 'waiting'}, tx ${ok.S ? 'ok' : 'waiting'})` +
                      `\n  rx:\n    ${await tail(R)}\n  tx:\n    ${await tail(S)}`);
    }
    await sleep(3000); // the jitter buffers have started
    let cover = null;
    if (kase === 'hidden-sender') {
      cover = await tx.open('about:blank');
      await cover.front();
    } else if (kase === 'hidden-receiver') {
      cover = await rx.open('about:blank');
      await cover.front();
    }
    await sleep(2000);
    await R.eval('__tap.start(), 1');
    if (both) await S.eval('__tap.start(), 1');
    await sleep(SECONDS * 1000);
    const heard = {rx: await recorded(R), tx: both ? await recorded(S) : null};
    const hidden = {R: await R.eval('document.visibilityState'), S: await S.eval('document.visibilityState')};
    keepWav(`${kase}-rx`, heard.rx);
    keepWav(`${kase}-tx`, heard.tx);
    return {kase, heard, hidden, rx_said: await say(R), tx_said: await say(S)};
  } finally {
    tx.quit();
    rx.quit();
  }
}

const relay = await startRelay();
const site = await startSite(relay.ws);
let n = 0, failed = false;
for (const kase of CASES) {
  n++;
  try {
    const r = await runCase(site, kase, n);
    const line = (who, b) => b ? `${who} heard ${String(b.a.heard).padStart(5)}% (level ${b.a.level}, ` +
                                 `gaps ${b.a.gaps}, longest ${b.a.longest_gap_ms} ms, ${b.a.seconds} s)`
                               : `${who} recorded nothing`;
    console.log(`${kase.padEnd(16)} ${line('rx', r.heard.rx)}` +
                (kase === 'visible' ? `  ${line('tx', r.heard.tx)}` : '') +
                `  visibility rx ${r.hidden.R} tx ${r.hidden.S}`);
    for (const l of r.rx_said) console.log('    rx | ' + l);
    for (const l of r.tx_said) console.log('    tx | ' + l);
    const low = b => !b || b.a.heard < MIN_HEARD;
    if (EXPECT && (low(r.heard.rx) || (kase === 'visible' && low(r.heard.tx)))) {
      console.log(`    FAIL: ${kase}: a voice heard under ${MIN_HEARD}% of the time`);
      failed = true;
    }
  } catch (e) {
    console.log(`${kase.padEnd(16)} ERROR ${e.message}`);
    failed = true;
  }
}
cleanup();
process.exit(failed ? 1 : 0);

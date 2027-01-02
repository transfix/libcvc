// g1_web_page.js: the page around the g1_web module (g1_web.cpp). It puts the Menagerie's G1 into
// the module's file system, builds the walker, and every animation frame steps it by the 20 ms
// control periods real time has brought, timing each call, then draws it as humanoid@1's boxes with
// WebGL2. The keys give it velocity commands. "Replay the gate trace" walks humanoid_gate_test's
// schedule from a fresh stand and says how far this build's robot goes apart from the one the
// trace was recorded on (the same [humanoid-gate] line the test prints), and "Benchmark" times
// 60 s of walking as fast as the module runs. window.g1 has the same as functions, for scripts.
'use strict';

const PERIOD = 0.02; // s: one policy evaluation and 10 MuJoCo steps of 2 ms
const JOINTS = 29;
const CHECKPOINTS = [50, 250, 500, 1500, 3000]; // periods: 1, 5, 10, 30, 60 s

const $ = (id) => document.getElementById(id);
const status = (s) => { $('status').textContent = s; };

let api = null; // the module's functions, once it runs
const keys = new Set();
const view = { yaw: -2.4, pitch: 0.35, dist: 3.6, target: [0, 0, 0.75] };
let pushing = 0;
let busy = null; // a replay or a benchmark that owns the walker while it runs
const timing = { frames: [], loadMs: 0, fetchMs: 0, bytes: 0 };
let simTime = 0, wallTime = 0, carry = 0, fallen = false;

// ---------------------------------------------------------------- the module
window.Module = {
  print: (s) => console.log(s),
  printErr: (s) => console.warn(s),
  locateFile: (p) => p,
  onRuntimeInitialized: () => { start().catch((e) => { status('failed: ' + e.message); console.error(e); }); },
};
{
  const s = document.createElement('script');
  s.src = 'g1_web.js';
  s.onerror = () => status('failed to load g1_web.js');
  document.head.appendChild(s);
}

async function loadModel() {
  const t0 = performance.now();
  const list = await (await fetch('mujoco-menagerie/unitree_g1.preload.json')).json();
  let bytes = 0;
  await Promise.all(list.preload.map(async (path) => {
    const r = await fetch(path);
    if (!r.ok) throw new Error(`${path}: ${r.status}`);
    const data = new Uint8Array(await r.arrayBuffer());
    bytes += data.length;
    const full = '/' + path;
    Module.FS.mkdirTree(full.slice(0, full.lastIndexOf('/')));
    Module.FS.writeFile(full, data);
  }));
  timing.fetchMs = performance.now() - t0;
  timing.bytes = bytes;
}

async function start() {
  api = {
    open: Module.cwrap('g1w_open', 'number', ['string']),
    error: Module.cwrap('g1w_error', 'string', []),
    version: Module.cwrap('g1w_version', 'string', []),
    reset: Module.cwrap('g1w_reset', null, ['number', 'number', 'number']),
    command: Module.cwrap('g1w_command', null, ['number', 'number', 'number']),
    push: Module.cwrap('g1w_push', null, ['number', 'number', 'number']),
    step: Module.cwrap('g1w_step', 'number', ['number']),
    state: Module.cwrap('g1w_state', 'number', []),
    bones: Module.cwrap('g1w_bones', 'number', []),
    boneCount: Module.cwrap('g1w_bone_count', 'number', []),
    digest: Module.cwrap('g1w_digest', 'string', []),
    standing: Module.cwrap('g1w_standing', 'number', []),
  };
  status('fetching the G1 (Menagerie unitree_g1)…');
  await loadModel();
  status('compiling the model…');
  const t0 = performance.now();
  if (api.open('/mujoco-menagerie') !== 0) throw new Error(api.error());
  timing.loadMs = performance.now() - t0;
  status('');
  console.log(`[g1-web] ${api.version()}: the G1's ${(timing.bytes / 1e6).toFixed(1)} MB fetched in ` +
              `${timing.fetchMs.toFixed(0)} ms, compiled in ${timing.loadMs.toFixed(0)} ms`);
  initGl();
  hookInput();
  requestAnimationFrame(frame);
}

function readState() {
  const p = api.state() / 8;
  const h = Module.HEAPF64;
  const s = h.subarray(p, p + 13 + JOINTS);
  return {
    x: s[0], y: s[1], z: s[2], yaw: s[3], quat: [s[4], s[5], s[6], s[7]],
    vel: [s[8], s[9], s[10]], power: s[11], time: s[12], q: Array.from(s.subarray(13)),
  };
}

// ---------------------------------------------------------------- the keys' command
function keyCommand() {
  const run = keys.has('Shift');
  let vx = 0, vy = 0, wz = 0;
  if (keys.has('w')) vx += run ? 1.0 : 0.6;
  if (keys.has('s')) vx -= 0.4;
  if (keys.has('a')) vy += 0.3;
  if (keys.has('d')) vy -= 0.3;
  if (keys.has('q')) wz += 0.6;
  if (keys.has('e')) wz -= 0.6;
  return [vx, vy, wz];
}

function hookInput() {
  const name = (e) => (e.key === 'Shift' ? 'Shift' : e.key.toLowerCase());
  addEventListener('keydown', (e) => { keys.add(name(e)); });
  addEventListener('keyup', (e) => { keys.delete(name(e)); });
  addEventListener('blur', () => keys.clear());
  const c = $('view');
  let drag = null;
  c.addEventListener('pointerdown', (e) => { drag = [e.clientX, e.clientY]; c.setPointerCapture(e.pointerId); });
  c.addEventListener('pointerup', () => { drag = null; });
  c.addEventListener('pointermove', (e) => {
    if (!drag) return;
    view.yaw -= (e.clientX - drag[0]) * 0.006;
    view.pitch = Math.min(1.4, Math.max(-0.1, view.pitch + (e.clientY - drag[1]) * 0.006));
    drag = [e.clientX, e.clientY];
  });
  c.addEventListener('wheel', (e) => { view.dist = Math.min(15, Math.max(1.2, view.dist * Math.exp(e.deltaY * 0.001))); });
  $('reset').onclick = () => { if (!busy) { api.reset(0, 0, 0); fallen = false; } };
  $('push').onclick = () => {
    if (busy) return;
    const s = readState();
    const a = s.yaw + Math.PI / 2; // from its right: toward its left
    api.push(100 * Math.cos(a), 100 * Math.sin(a), 5); // 100 N for 0.1 s: 10 N s
  };
  $('bench').onclick = () => { if (!busy) bench(); };
  $('replay').onclick = () => { if (!busy) replayGate(); };
}

// ---------------------------------------------------------------- stepping in real time
function frame(now) {
  const dt = frame.last === undefined ? 0 : Math.min(0.25, (now - frame.last) / 1000);
  frame.last = now;
  if (!busy) {
    carry += dt;
    let n = 0;
    while (carry >= PERIOD) { carry -= PERIOD; ++n; }
    if (n > 0) {
      const [vx, vy, wz] = keyCommand();
      api.command(vx, vy, wz);
      const t0 = performance.now();
      fallen = api.step(n) === 1;
      const ms = performance.now() - t0;
      timing.frames.push({ t: now, n, ms, frame: dt * 1000 });
      simTime += n * PERIOD;
    } else {
      timing.frames.push({ t: now, n: 0, ms: 0, frame: dt * 1000 });
    }
    wallTime += dt;
    while (timing.frames.length && now - timing.frames[0].t > 3000) timing.frames.shift();
  }
  draw();
  if (!busy) showStats();
  requestAnimationFrame(frame);
}

function stats() {
  const f = timing.frames;
  let n = 0, ms = 0, frameMs = 0, worst = 0;
  const per = [];
  for (const e of f) {
    n += e.n; ms += e.ms; frameMs += e.frame;
    if (e.n > 0) { per.push(e.ms / e.n); worst = Math.max(worst, e.ms); }
  }
  per.sort((a, b) => a - b);
  const pct = (p) => (per.length ? per[Math.min(per.length - 1, Math.floor(p * per.length))] : 0);
  return {
    fps: f.length ? (1000 * f.length) / Math.max(1, frameMs) : 0,
    msPerPeriod: n ? ms / n : 0, p50: pct(0.5), p95: pct(0.95),
    msPerFrame: f.length ? ms / f.length : 0, worstFrameMs: worst,
    loadMs: timing.loadMs, fetchMs: timing.fetchMs, modelBytes: timing.bytes,
  };
}

function showStats() {
  if (!api) return;
  const s = readState(), t = stats();
  const rows = [
    ['MuJoCo', api.version()],
    ['model', `${(timing.bytes / 1e6).toFixed(1)} MB, compiled in ${timing.loadMs.toFixed(0)} ms`],
    ['step, per 20 ms period', `${t.msPerPeriod.toFixed(2)} ms (p50 ${t.p50.toFixed(2)}, p95 ${t.p95.toFixed(2)})`],
    ['step, per frame', `${t.msPerFrame.toFixed(2)} ms (worst ${t.worstFrameMs.toFixed(1)})`],
    ['frames', `${t.fps.toFixed(0)} fps`],
    ['pelvis', `(${s.x.toFixed(2)}, ${s.y.toFixed(2)}, ${s.z.toFixed(2)}) m`],
    ['heading, speed', `${s.yaw.toFixed(2)} rad, ${Math.hypot(s.vel[0], s.vel[1]).toFixed(2)} m/s`],
    ['motors', `${s.power.toFixed(0)} W`],
    ['state', fallen ? 'fallen' : api.standing() ? 'standing' : 'walking'],
  ];
  $('stats').innerHTML = rows.map(([k, v]) => `<tr><td>${k}</td><td>${v}</td></tr>`).join('');
}

// ---------------------------------------------------------------- benchmark and gate replay
// Runs BODY(p) for periods 0..N-1 in slices of about 30 ms each frame, so the page stays drawn.
function slices(n, body) {
  return new Promise((resolve) => {
    let p = 0, inStep = 0;
    const tick = () => {
      const end = performance.now() + 30;
      while (p < n && performance.now() < end) {
        const t0 = performance.now();
        body(p);
        inStep += performance.now() - t0;
        ++p;
      }
      if (p < n) setTimeout(tick, 0); else resolve(inStep);
    };
    tick();
  });
}

async function bench() {
  busy = 'bench';
  api.reset(0, 0, 0);
  api.command(0.6, 0, 0);
  $('gate').textContent = 'benchmark: 60 s walking at 0.6 m/s…';
  let stepMs = 0;
  const total = await slices(3000, () => {
    const t0 = performance.now();
    api.step(1);
    stepMs += performance.now() - t0;
  });
  const s = readState();
  const r = { periods: 3000, msPerPeriod: stepMs / 3000, realTime: (PERIOD * 1000) / (stepMs / 3000), walkedM: Math.hypot(s.x, s.y) };
  $('gate').textContent = `benchmark: ${r.msPerPeriod.toFixed(3)} ms a period, ${r.realTime.toFixed(1)}x real time; walked ${r.walkedM.toFixed(2)} m`;
  console.log('[g1-web-bench] ' + JSON.stringify(r));
  api.reset(0, 0, 0);
  busy = null;
  window.g1.lastBench = r;
  return r;
}

function angleDiff(a, b) {
  let d = (a - b) % (2 * Math.PI);
  if (d > Math.PI) d -= 2 * Math.PI;
  if (d < -Math.PI) d += 2 * Math.PI;
  return Math.abs(d);
}

async function replayGate(url = 'humanoid_gate_trace.json') {
  busy = 'replay';
  $('gate').textContent = 'replaying the gate trace…';
  const trace = await (await fetch(url)).json();
  const segs = trace.segments;
  const segAt = (p) => segs.find((s) => p < s[0]) || segs[segs.length - 1];
  api.reset(0, 0, 0);
  const samples = new Map(trace.samples.map((s) => [s[0], s]));
  let firstDiff = 0, fellAt = -1, stepMs = 0;
  let pos = 0, dz = 0, yaw = 0, q = 0;
  const at = [];
  const compare = (period) => {
    const w = samples.get(period);
    if (!w) return;
    const g = readState();
    pos = Math.max(pos, Math.hypot(g.x - w[1], g.y - w[2]));
    dz = Math.max(dz, Math.abs(g.z - w[3]));
    yaw = Math.max(yaw, angleDiff(g.yaw, w[4]));
    for (let j = 0; j < JOINTS; ++j) q = Math.max(q, Math.abs(g.q[j] - w[5 + j]));
    if (CHECKPOINTS.includes(period))
      at.push({ t: period * PERIOD, pos_m: pos, dz_m: dz, yaw_rad: yaw, joint_rad: q });
  };
  compare(0);
  await slices(trace.periods, (p) => {
    const s = segAt(p);
    api.command(s[1], s[2], s[3]);
    const t0 = performance.now();
    const fell = api.step(1) === 1;
    stepMs += performance.now() - t0;
    if (fell && fellAt < 0) fellAt = p + 1;
    if (!firstDiff && api.digest() !== trace.hashes[p]) firstDiff = p + 1;
    if ((p + 1) % trace.sample_every === 0) compare(p + 1);
  });
  const r = {
    platform: 'wasm32 (emscripten, ' + browserName() + ')', recorded_on: trace.recorded_on,
    mujoco: api.version(), exact: firstDiff === 0, first_diff: firstDiff, periods: trace.periods,
    at, fell_at: fellAt, ms_per_period: stepMs / trace.periods,
  };
  const fmt = (x) => x.toExponential(2);
  $('gate').textContent =
    `gate trace (recorded on ${trace.recorded_on}):\n` +
    (r.exact ? 'every period\'s digest matches\n' : `parts at period ${firstDiff} (${(firstDiff * PERIOD).toFixed(2)} s)\n`) +
    '   t     pelvis m   height m   yaw rad   joints rad\n' +
    at.map((a) => `${String(a.t).padStart(4)} s  ${fmt(a.pos_m)}  ${fmt(a.dz_m)}  ${fmt(a.yaw_rad)}  ${fmt(a.joint_rad)}`).join('\n') +
    `\n${r.ms_per_period.toFixed(3)} ms a period` + (fellAt >= 0 ? `; FELL at ${(fellAt * PERIOD).toFixed(2)} s` : '');
  console.log('[humanoid-gate] ' + JSON.stringify(r));
  api.reset(0, 0, 0);
  busy = null;
  window.g1.lastReplay = r;
  return r;
}

function browserName() {
  const u = navigator.userAgent;
  const m = u.match(/(Edg|Chrome|Firefox|Version)\/([\d.]+)/);
  return m ? `${m[1] === 'Version' ? 'Safari' : m[1]} ${m[2]}` : 'browser';
}

window.g1 = { replayGate, bench, stats, state: () => readState(), timing };

// ---------------------------------------------------------------- drawing
let gl, boxProg, groundProg, cube, ground;

function shader(type, src) {
  const s = gl.createShader(type);
  gl.shaderSource(s, src);
  gl.compileShader(s);
  if (!gl.getShaderParameter(s, gl.COMPILE_STATUS)) throw new Error(gl.getShaderInfoLog(s));
  return s;
}
function program(vs, fs) {
  const p = gl.createProgram();
  gl.attachShader(p, shader(gl.VERTEX_SHADER, vs));
  gl.attachShader(p, shader(gl.FRAGMENT_SHADER, fs));
  gl.linkProgram(p);
  if (!gl.getProgramParameter(p, gl.LINK_STATUS)) throw new Error(gl.getProgramInfoLog(p));
  return p;
}

function initGl() {
  gl = $('view').getContext('webgl2', { antialias: true });
  if (!gl) throw new Error('no WebGL2');
  boxProg = program(`#version 300 es
    in vec3 aPos; in vec3 aNrm;
    uniform mat4 uVP; uniform mat4 uM;
    out vec3 vN;
    void main() { vN = mat3(uM) * aNrm; gl_Position = uVP * uM * vec4(aPos, 1.0); }`,
  `#version 300 es
    precision highp float;
    in vec3 vN; uniform vec3 uColor; out vec4 o;
    void main() {
      vec3 n = normalize(vN);
      float l = 0.35 + 0.65 * max(0.0, dot(n, normalize(vec3(0.4, 0.3, 0.85))));
      o = vec4(uColor * l, 1.0);
    }`);
  groundProg = program(`#version 300 es
    in vec3 aPos; uniform mat4 uVP; out vec2 vXY;
    void main() { vXY = aPos.xy; gl_Position = uVP * vec4(aPos, 1.0); }`,
  `#version 300 es
    precision highp float;
    in vec2 vXY; out vec4 o;
    void main() {
      vec2 c = floor(vXY);
      float k = mod(c.x + c.y, 2.0);
      vec2 g = abs(fract(vXY) - 0.5);
      float line = step(0.48, max(g.x, g.y));
      vec3 col = mix(vec3(0.20, 0.23, 0.26), vec3(0.24, 0.27, 0.31), k);
      o = vec4(mix(col, vec3(0.32, 0.36, 0.41), line), 1.0);
    }`);
  // The unit cube (-0.5..0.5), 6 faces with their normals.
  const P = [], N = [];
  const faces = [[0, 1], [0, -1], [1, 1], [1, -1], [2, 1], [2, -1]];
  for (const [ax, s] of faces) {
    const u = (ax + 1) % 3, v = (ax + 2) % 3;
    const corner = (a, b) => { const p = [0, 0, 0]; p[ax] = 0.5 * s; p[u] = a; p[v] = b; return p; };
    const quad = s > 0 ? [[-.5, -.5], [.5, -.5], [.5, .5], [-.5, -.5], [.5, .5], [-.5, .5]]
                       : [[-.5, -.5], [.5, .5], [.5, -.5], [-.5, -.5], [-.5, .5], [.5, .5]];
    for (const [a, b] of quad) { P.push(...corner(a, b)); const n = [0, 0, 0]; n[ax] = s; N.push(...n); }
  }
  cube = vao(boxProg, { aPos: P, aNrm: N });
  cube.count = P.length / 3;
  const G = 100;
  ground = vao(groundProg, { aPos: [-G, -G, 0, G, -G, 0, G, G, 0, -G, -G, 0, G, G, 0, -G, G, 0] });
  ground.count = 6;
}

function vao(prog, attrs) {
  const v = gl.createVertexArray();
  gl.bindVertexArray(v);
  for (const [name, data] of Object.entries(attrs)) {
    const b = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER, b);
    gl.bufferData(gl.ARRAY_BUFFER, new Float32Array(data), gl.STATIC_DRAW);
    const loc = gl.getAttribLocation(prog, name);
    gl.enableVertexAttribArray(loc);
    gl.vertexAttribPointer(loc, 3, gl.FLOAT, false, 0, 0);
  }
  gl.bindVertexArray(null);
  return { vao: v };
}

// Column-major 4x4 matrices.
function mul(a, b) {
  const o = new Float32Array(16);
  for (let c = 0; c < 4; ++c)
    for (let r = 0; r < 4; ++r) {
      let s = 0;
      for (let k = 0; k < 4; ++k) s += a[k * 4 + r] * b[c * 4 + k];
      o[c * 4 + r] = s;
    }
  return o;
}
function perspective(fovy, aspect, near, far) {
  const f = 1 / Math.tan(fovy / 2), nf = 1 / (near - far);
  return new Float32Array([f / aspect, 0, 0, 0, 0, f, 0, 0, 0, 0, (far + near) * nf, -1, 0, 0, 2 * far * near * nf, 0]);
}
function lookAt(eye, at, up) {
  const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
  const norm = (a) => { const l = Math.hypot(...a); return [a[0] / l, a[1] / l, a[2] / l]; };
  const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const z = norm(sub(eye, at)), x = norm(cross(up, z)), y = cross(z, x);
  return new Float32Array([x[0], y[0], z[0], 0, x[1], y[1], z[1], 0, x[2], y[2], z[2], 0, -dot(x, eye), -dot(y, eye), -dot(z, eye), 1]);
}
// T(c) R(q) S(s), q = (w, x, y, z).
function boxMatrix(c, q, s) {
  const [w, x, y, z] = q;
  const R = [1 - 2 * (y * y + z * z), 2 * (x * y + w * z), 2 * (x * z - w * y),
             2 * (x * y - w * z), 1 - 2 * (x * x + z * z), 2 * (y * z + w * x),
             2 * (x * z + w * y), 2 * (y * z - w * x), 1 - 2 * (x * x + y * y)];
  return new Float32Array([R[0] * s[0], R[1] * s[0], R[2] * s[0], 0, R[3] * s[1], R[4] * s[1], R[5] * s[1], 0,
                           R[6] * s[2], R[7] * s[2], R[8] * s[2], 0, c[0], c[1], c[2], 1]);
}

function draw() {
  if (!gl) return;
  const c = gl.canvas, dpr = Math.min(2, devicePixelRatio || 1);
  const w = Math.floor(c.clientWidth * dpr), h = Math.floor(c.clientHeight * dpr);
  if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
  gl.viewport(0, 0, w, h);
  gl.clearColor(0.08, 0.09, 0.11, 1);
  gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
  gl.enable(gl.DEPTH_TEST);
  const s = readState();
  view.target[0] += (s.x - view.target[0]) * 0.1;
  view.target[1] += (s.y - view.target[1]) * 0.1;
  const cp = Math.cos(view.pitch);
  const eye = [view.target[0] + view.dist * cp * Math.cos(view.yaw),
               view.target[1] + view.dist * cp * Math.sin(view.yaw),
               view.target[2] + view.dist * Math.sin(view.pitch)];
  const vp = mul(perspective(0.9, w / Math.max(1, h), 0.05, 300), lookAt(eye, view.target, [0, 0, 1]));
  gl.useProgram(groundProg);
  gl.uniformMatrix4fv(gl.getUniformLocation(groundProg, 'uVP'), false, vp);
  gl.bindVertexArray(ground.vao);
  gl.drawArrays(gl.TRIANGLES, 0, ground.count);
  gl.useProgram(boxProg);
  gl.uniformMatrix4fv(gl.getUniformLocation(boxProg, 'uVP'), false, vp);
  const uM = gl.getUniformLocation(boxProg, 'uM'), uC = gl.getUniformLocation(boxProg, 'uColor');
  gl.bindVertexArray(cube.vao);
  const p = api.bones() / 4, n = api.boneCount(), F = Module.HEAPF32;
  for (let i = 0; i < n; ++i) {
    const b = F.subarray(p + 11 * i, p + 11 * (i + 1));
    gl.uniformMatrix4fv(uM, false, boxMatrix([b[0], b[1], b[2]], [b[3], b[4], b[5], b[6]], [b[7], b[8], b[9]]));
    gl.uniform3fv(uC, b[10] > 0.5 ? [0.95, 0.62, 0.25] : fallen ? [0.75, 0.35, 0.35] : [0.72, 0.76, 0.82]);
    gl.drawArrays(gl.TRIANGLES, 0, cube.count);
  }
  gl.bindVertexArray(null);
}

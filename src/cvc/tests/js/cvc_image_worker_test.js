// cvc_image_worker_test.js — the media cache's picture decoder (src/cvc/ariadne/web/
// cvc-image-worker.js) in node, in a stand-in for a worker's scope whose createImageBitmap and
// OffscreenCanvas record what they are asked: the size asked for (along the header's long side),
// a rotated photo downscaled the rest of the way on the canvas, the pixels sent back transferred,
// and a picture the browser can't decode answered as not decoded.
//
//   node src/cvc/tests/js/cvc_image_worker_test.js src/cvc/ariadne/web/cvc-image-worker.js
'use strict';
const assert = require('assert');
const fs = require('fs');
const vm = require('vm');

const file = process.argv[2];
if (!file) {
  console.error('usage: cvc_image_worker_test.js <cvc-image-worker.js>');
  process.exit(2);
}

// The scope. createImageBitmap answers with `decodeAs(blob, options)`: the size the browser's
// bitmap has, or a throw (a picture it can't decode). Each canvas keeps what was drawn on it.
const posted = [];
const asked = [];
const canvases = [];
let decodeAs = null;
class FakeBitmap {
  constructor(w, h) { this.width = w; this.height = h; this.closed = false; }
  close() { this.closed = true; }
}
const scope = {
  Blob: class { constructor(parts, opts) { this.parts = parts; this.type = (opts && opts.type) || ''; } },
  createImageBitmap: async (blob, options) => {
    asked.push({type: blob.type, bytes: blob.parts[0], options});
    const [w, h] = decodeAs(blob, options);
    const b = new FakeBitmap(w, h);
    asked[asked.length - 1].bitmap = b;
    return b;
  },
  OffscreenCanvas: class {
    constructor(w, h) {
      this.width = w;
      this.height = h;
      this.drawn = null;
      this.attrs = null;
      canvases.push(this);
    }
    getContext(kind, attrs) {
      assert.strictEqual(kind, '2d');
      this.attrs = attrs;
      const c = this;
      return {
        canvas: c,
        imageSmoothingQuality: 'low',
        drawImage(img, x, y, w, h) { c.drawn = {img, x, y, w, h, quality: this.imageSmoothingQuality}; },
        getImageData(x, y, w, h) {
          const data = new Uint8ClampedArray(w * h * 4);
          data[0] = 7; // a mark, to find in the pixels sent back
          return {width: w, height: h, data};
        },
      };
    }
  },
  postMessage: (m, transfer) => posted.push({m, transfer}),
  Uint8ClampedArray, Math, String, Promise,
};
vm.createContext(scope);
vm.runInContext(fs.readFileSync(file, 'utf8'), scope, {filename: file});

let passed = 0;
const check = (name, fn) => fn().then(() => { ++passed; console.log('ok   ' + name); });
const tick = () => new Promise((r) => setImmediate(r));
// Post `m` to the worker, and its answer once it has one.
async function send(m) {
  const from = posted.length;
  scope.onmessage({data: m});
  for (let i = 0; i < 50 && posted.length === from; ++i) await tick();
  assert.strictEqual(posted.length, from + 1, 'one answer');
  return posted[from];
}
const bytes = () => new ArrayBuffer(16);
// The worker's objects are its realm's (another Object): compared as JSON.
const same = (a, b, what) => assert.strictEqual(JSON.stringify(a), JSON.stringify(b), what);

(async () => {
  await check('it says it runs', async () => {
    same(posted.shift().m, {ready: true});
    assert.strictEqual(typeof scope.onmessage, 'function');
  });

  await check('a 3000x2250 JPEG is asked for at 2048 along its width, and read back at that size', async () => {
    decodeAs = (blob, o) => [o.resizeWidth, Math.ceil(2250 * o.resizeWidth / 3000)];
    const buf = bytes();
    const {m, transfer} = await send({id: 1, bytes: buf, type: 'image/jpeg', w: 3000, h: 2250, max: 2048});
    const a = asked[asked.length - 1];
    assert.strictEqual(a.type, 'image/jpeg');
    assert.strictEqual(a.bytes, buf);
    same(a.options, {resizeQuality: 'high', resizeWidth: 2048}, 'one side only');
    assert.strictEqual(m.id, 1);
    assert.strictEqual(m.ok, true);
    assert.strictEqual(m.w, 2048);
    assert.strictEqual(m.h, 1536);
    assert.strictEqual(m.pixels.byteLength, 2048 * 1536 * 4);
    assert.strictEqual(new Uint8Array(m.pixels)[0], 7, 'the canvas\'s pixels');
    assert.ok(transfer.length === 1 && transfer[0] === m.pixels, 'transferred, not copied');
    const c = canvases[canvases.length - 1];
    assert.deepStrictEqual([c.width, c.height], [2048, 1536]);
    same(c.attrs, {willReadFrequently: true}, 'a canvas in memory');
    assert.strictEqual(c.drawn.img, a.bitmap);
    assert.ok(a.bitmap.closed, 'the bitmap is closed');
  });

  await check('a portrait picture is asked for along its height', async () => {
    decodeAs = (blob, o) => [Math.ceil(3000 * o.resizeHeight / 4000), o.resizeHeight];
    const {m} = await send({id: 2, bytes: bytes(), type: 'image/png', w: 3000, h: 4000, max: 2048});
    same(asked[asked.length - 1].options, {resizeQuality: 'high', resizeHeight: 2048});
    assert.deepStrictEqual([m.ok, m.w, m.h], [true, 1536, 2048]);
  });

  await check('a picture within the cap is asked for as it is', async () => {
    decodeAs = () => [800, 600];
    const {m} = await send({id: 3, bytes: bytes(), type: 'image/jpeg', w: 800, h: 600, max: 2048});
    same(asked[asked.length - 1].options, {resizeQuality: 'high'});
    assert.deepStrictEqual([m.ok, m.w, m.h], [true, 800, 600]);
    const big = await send({id: 4, bytes: bytes(), type: 'image/jpeg', w: 5000, h: 100, max: 0});
    same(asked[asked.length - 1].options, {resizeQuality: 'high'}, 'max 0: none');
    assert.strictEqual(big.m.ok, true);
  });

  await check('a photo the browser turns (EXIF) comes back over the cap, and the canvas downscales it', async () => {
    // Landscape in its header, portrait once turned: 2048 wide is then 2731 high.
    decodeAs = (blob, o) => [o.resizeWidth, Math.ceil(3000 * o.resizeWidth / 2250)];
    const {m} = await send({id: 5, bytes: bytes(), type: 'image/jpeg', w: 3000, h: 2250, max: 2048});
    assert.deepStrictEqual([m.ok, m.w, m.h], [true, 1536, 2048]);
    const c = canvases[canvases.length - 1];
    assert.deepStrictEqual([c.drawn.w, c.drawn.h], [1536, 2048]);
    assert.strictEqual(c.drawn.quality, 'high');
  });

  await check('with a box to fit, a copy at its scale comes back too, both transferred', async () => {
    decodeAs = (blob, o) => [o.resizeWidth, Math.ceil(2250 * o.resizeWidth / 3000)];
    const from = canvases.length;
    const {m, transfer} = await send({id: 7, bytes: bytes(), type: 'image/jpeg', w: 3000, h: 2250,
                                      max: 2048, k: 0.3516});
    assert.deepStrictEqual([m.ok, m.w, m.h], [true, 2048, 1536]);
    // 0.3516 of 2048 x 1536 is 720 x 540; a little over, for rounding.
    assert.deepStrictEqual([m.fw, m.fh], [Math.ceil(2048 * 0.3516 * 1.01) + 2,
                                          Math.ceil(1536 * 0.3516 * 1.01) + 2]);
    assert.strictEqual(m.fit.byteLength, m.fw * m.fh * 4);
    assert.ok(transfer.length === 2 && transfer[0] === m.pixels && transfer[1] === m.fit);
    const c = canvases[canvases.length - 1];
    assert.strictEqual(canvases.length - from, 2, 'the picture, then its copy');
    assert.deepStrictEqual([c.drawn.w, c.drawn.h, c.drawn.quality], [m.fw, m.fh, 'high']);
    assert.strictEqual(c.drawn.img, asked[asked.length - 1].bitmap, 'drawn from the bitmap');
    // A box that keeps most of the picture: no copy.
    const near = await send({id: 8, bytes: bytes(), type: 'image/jpeg', w: 3000, h: 2250,
                             max: 2048, k: 0.9});
    assert.strictEqual(near.m.fit, null);
    assert.strictEqual(near.transfer.length, 1);
  });

  await check('a picture the browser can\'t decode is answered as not decoded, saying why', async () => {
    decodeAs = () => { throw new Error('The source image could not be decoded.'); };
    const {m, transfer} = await send({id: 6, bytes: bytes(), type: 'image/jpeg', w: 10, h: 10, max: 2048});
    assert.strictEqual(m.id, 6);
    assert.strictEqual(m.ok, false);
    assert.match(m.error, /could not be decoded/);
    assert.strictEqual(transfer, undefined);
  });

  console.log(`cvc_image_worker: ${passed} passed`);
})().catch((e) => {
  console.error('FAIL', e);
  process.exit(1);
});

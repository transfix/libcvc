// cvc-image-worker.js — the media cache's pictures (cvc/ariadne/media.h) decoded by the browser, off
// the page's thread, for libcvc's single-threaded browser builds (arigl-web, ari's pages):
// docs/roadmap/ARIADNE_MEDIA.md §2. A page serves it beside its module's .js (arigl.js, ari.js).
//
// media.cpp starts this worker the first time a picture comes in, and posts each picture to it:
//   {id, bytes, type, w, h, max, k}
// bytes: the encoded file (an ArrayBuffer, transferred); type: its MIME type; w x h: the size its
// header gives; max: the long side to downscale to (ImageCache::Limits::max_image_px; 0 for none);
// k: how much the box waiting for it scales that down again (fit_scale; 1 for not at all).
// createImageBitmap decodes and downscales the picture (the browser does both off this thread as
// well), and an OffscreenCanvas reads its pixels back. The answer is
//   {id, ok: true, w, h, pixels, fw, fh, fit}
//       pixels: RGBA, w * h * 4 bytes (an ArrayBuffer, transferred). With a k well under 1, fit is
//       the picture downscaled by k again (fw x fh, a little over, transferred), which the box is
//       fitted from: fewer pixels for the page's thread to resample than the w x h it keeps for
//       other boxes. Otherwise fit is null.
//   {id, ok: false, error}         the browser could not, and media.cpp decodes it with stb.
// The worker posts {ready: true} once it runs.
//
// The size asked for is along the header's long side only. The browser applies a JPEG's EXIF
// orientation (Chrome does even with imageOrientation 'none'), and a rotated photo's long side is
// then the other one: asking for both sides would stretch it, while along one side it comes back
// over `max`, and the canvas downscales it the rest of the way.
'use strict';

// createImageBitmap's options for a picture whose header says w x h.
function resizeOptions(w, h, max) {
  const o = {resizeQuality: 'high'};
  if (max > 0 && Math.max(w, h) > max) {
    if (w >= h) o.resizeWidth = max;
    else o.resizeHeight = max;
  }
  return o;
}

// bw x bh with its long side at most `max`, its aspect kept (as media.cpp's stb path rounds).
function fitted(bw, bh, max) {
  const long = Math.max(bw, bh);
  if (!(max > 0) || long <= max) return [bw, bh];
  const k = max / long;
  return [Math.max(1, Math.round(bw * k)), Math.max(1, Math.round(bh * k))];
}

// The box's copy of a w x h picture, k of it on each side and a little over (rounding), or null
// when that is not much smaller than the picture.
function boxSize(w, h, k) {
  if (!(k > 0 && k < 1)) return null;
  const fw = Math.min(w, Math.ceil(w * k * 1.01) + 2);
  const fh = Math.min(h, Math.ceil(h * k * 1.01) + 2);
  return fw * fh * 2 <= w * h ? [fw, fh] : null;
}

// `bitmap` drawn at w x h on a canvas in memory (not on the GPU: its pixels are read back once).
function readBack(bitmap, w, h) {
  const g = new OffscreenCanvas(w, h).getContext('2d', {willReadFrequently: true});
  g.imageSmoothingQuality = 'high';
  g.drawImage(bitmap, 0, 0, w, h);
  return g.getImageData(0, 0, w, h).data.buffer;
}

async function decode(m) {
  const blob = new Blob([m.bytes], m.type ? {type: m.type} : {});
  const bitmap = await createImageBitmap(blob, resizeOptions(m.w, m.h, m.max));
  try {
    const [w, h] = fitted(bitmap.width, bitmap.height, m.max);
    const box = boxSize(w, h, m.k);
    return {w, h, pixels: readBack(bitmap, w, h), fw: box ? box[0] : 0, fh: box ? box[1] : 0,
            fit: box ? readBack(bitmap, box[0], box[1]) : null};
  } finally {
    bitmap.close();
  }
}

onmessage = (e) => {
  const m = e.data;
  decode(m).then(
      (r) => postMessage({id: m.id, ok: true, w: r.w, h: r.h, pixels: r.pixels, fw: r.fw,
                          fh: r.fh, fit: r.fit}, r.fit ? [r.pixels, r.fit] : [r.pixels]),
      (err) => postMessage({id: m.id, ok: false, error: String((err && err.message) || err)}));
};
postMessage({ready: true});

/*
  Copyright 2024 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or modify it under the
  terms of the GNU Lesser General Public License version 2.1 as published by the
  Free Software Foundation.
*/

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <cvc/core/app.h>
#include <cvc/image/image.h>
#include <mutex>
#include <stdexcept>
#include <vector>

namespace cvc {

// ── cvc::image value type ────────────────────────────────────────────────────

image::image() {}

image::image(int w, int h, pixel_format f, data_type dt) : _w(w), _h(h), _fmt(f), _dt(dt) {
  if (w > 0 && h > 0) {
    std::size_t n = size_bytes();
    _data.reset(new unsigned char[n]);
    std::memset(_data.get(), 0, n);
  }
}

image::image(int w, int h, pixel_format f, data_type dt, const void *src)
    : _w(w), _h(h), _fmt(f), _dt(dt) {
  if (w > 0 && h > 0) {
    std::size_t n = size_bytes();
    _data.reset(new unsigned char[n]);
    if (src)
      std::memcpy(_data.get(), src, n);
    else
      std::memset(_data.get(), 0, n);
  }
}

image::image(int w, int h, pixel_format f, data_type dt, const void *bytes,
             std::shared_ptr<void> keepalive)
    : _w(w), _h(h), _fmt(f), _dt(dt) {
  if (w > 0 && h > 0 && bytes) {
    unsigned char *p = const_cast<unsigned char *>(static_cast<const unsigned char *>(bytes));
    // Alias the foreign bytes: wrap them in a shared_array whose deleter does
    // NOT free them (the captured keepalive owns them) and that holds the
    // keepalive alive for exactly as long as this buffer and any copy-on-write
    // copy / storage() handle. This deliberately overrides boost's default
    // checked_array_deleter (delete[]), which must never run on foreign storage.
    _data = boost::shared_array<unsigned char>(
        p, [keep = std::move(keepalive)](unsigned char *) noexcept { /* keepalive owns p */ });
    _adopted = true;
  }
}

int image::channels() const {
  switch (_fmt) {
  case pixel_format::GRAY:
    return 1;
  case pixel_format::GRAY_ALPHA:
    return 2;
  case pixel_format::RGB:
    return 3;
  case pixel_format::RGBA:
    return 4;
  }
  return 4;
}

std::size_t image::bytes_per_channel() const {
  switch (_dt) {
  case data_type::u8:
    return 1;
  case data_type::u16:
    return 2;
  case data_type::f32:
    return 4;
  }
  return 1;
}

void image::detach() {
  // Copy-on-write: if the buffer is shared OR aliases foreign (adopted) storage,
  // give this image its own private, writable copy before any mutation. An
  // adopted buffer has use_count()==1 (its keepalive lives inside the deleter,
  // not as a second shared_array ref), so the plain use_count()>1 test alone
  // would hand a writable pointer into immutable, shared frame bytes.
  if (_data && (_adopted || _data.use_count() > 1)) {
    std::size_t n = size_bytes();
    boost::shared_array<unsigned char> copy(new unsigned char[n]);
    std::memcpy(copy.get(), _data.get(), n);
    _data = copy;
    _adopted = false; // now owns a private heap buffer
  }
}

unsigned char *image::data() {
  detach();
  return _data.get();
}

image image::flipped_vertical() const {
  if (empty())
    return *this;
  image out(_w, _h, _fmt, _dt);
  std::size_t stride = row_stride_bytes();
  const unsigned char *src = _data.get();
  unsigned char *dst = out._data.get();
  for (int y = 0; y < _h; ++y)
    std::memcpy(dst + std::size_t(y) * stride, src + std::size_t(_h - 1 - y) * stride, stride);
  return out;
}

image image::resized(int w, int h, resize_filter filter) const {
  if (empty() || w <= 0 || h <= 0)
    return image(w, h, _fmt, _dt);
  image out(w, h, _fmt, _dt);
  const std::size_t bpp = bytes_per_pixel();
  const int nch = channels();
  const unsigned char *src = _data.get();
  unsigned char *dst = out._data.get();

  // Box (area-average) downscale — the quality path for LOD mips. Each output
  // pixel averages the source pixels whose columns/rows map into its footprint,
  // so an exact 2x downscale is a 2x2 average. u8 only (1 byte/channel); other
  // types fall through to nearest, as does any upscale.
  if (filter == resize_filter::box && _dt == data_type::u8 && w <= _w && h <= _h) {
    // Each output column's source columns, once; then a row of sums a channel, filled from the
    // source rows in order. A picture's downscale to the media cache's 2048 px took half its load
    // in a browser, computing the spans per pixel and channel (2026-12-06).
    std::vector<int> xs0(w), xs1(w);
    for (int x = 0; x < w; ++x) {
      xs0[x] = static_cast<int>((static_cast<long long>(x) * _w) / w);
      xs1[x] = std::max(xs0[x] + 1, static_cast<int>((static_cast<long long>(x + 1) * _w) / w));
    }
    std::vector<std::uint64_t> acc(std::size_t(w) * nch);
    for (int y = 0; y < h; ++y) {
      int sy0 = static_cast<int>((static_cast<long long>(y) * _h) / h);
      int sy1 = static_cast<int>((static_cast<long long>(y + 1) * _h) / h);
      if (sy1 <= sy0)
        sy1 = sy0 + 1;
      std::fill(acc.begin(), acc.end(), 0);
      for (int sy = sy0; sy < sy1; ++sy) {
        const unsigned char *row = src + std::size_t(sy) * _w * bpp;
        for (int x = 0; x < w; ++x) {
          std::uint64_t *a = &acc[std::size_t(x) * nch];
          const unsigned char *p = row + std::size_t(xs0[x]) * bpp;
          for (int sx = xs0[x]; sx < xs1[x]; ++sx, p += bpp)
            for (int c = 0; c < nch; ++c)
              a[c] += p[c];
        }
      }
      unsigned char *d = dst + std::size_t(y) * w * bpp;
      for (int x = 0; x < w; ++x) {
        const std::uint64_t cnt = std::uint64_t(xs1[x] - xs0[x]) * std::uint64_t(sy1 - sy0);
        for (int c = 0; c < nch; ++c)
          d[std::size_t(x) * bpp + c] =
              static_cast<unsigned char>((acc[std::size_t(x) * nch + c] + cnt / 2) / cnt);
      }
    }
    return out;
  }

  // Nearest-neighbour resample (works for any format/type; the Magick handler can
  // resample too).
  for (int y = 0; y < h; ++y) {
    int sy = static_cast<int>((static_cast<long long>(y) * _h) / h);
    if (sy >= _h)
      sy = _h - 1;
    for (int x = 0; x < w; ++x) {
      int sx = static_cast<int>((static_cast<long long>(x) * _w) / w);
      if (sx >= _w)
        sx = _w - 1;
      std::memcpy(dst + (std::size_t(y) * w + x) * bpp, src + (std::size_t(sy) * _w + sx) * bpp,
                  bpp);
    }
  }
  return out;
}

image image::converted(pixel_format f, data_type dt) const {
  if (f == _fmt && dt == _dt)
    return *this;
  if (empty())
    return image(_w, _h, f, dt);
  // Channel conversion is implemented for the common 8-bit texture path; other
  // per-channel types (u16/f32) round-trip only when the format is unchanged.
  if (dt != _dt)
    throw std::runtime_error("cvc::image::converted: data_type conversion not yet implemented");
  if (_dt != data_type::u8)
    throw std::runtime_error("cvc::image::converted: channel conversion implemented for u8 only");

  auto lum = [](int r, int g, int b) -> unsigned char {
    return static_cast<unsigned char>((r * 77 + g * 150 + b * 29) >> 8); // Rec.601-ish
  };
  image out(_w, _h, f, data_type::u8);
  const int sc = channels();
  const int dc = out.channels();
  const unsigned char *s = _data.get();
  unsigned char *d = out._data.get();
  std::size_t px = static_cast<std::size_t>(_w) * _h;
  for (std::size_t i = 0; i < px; ++i, s += sc, d += dc) {
    // read source as RGBA (fill sensible defaults for missing channels)
    unsigned char r, g, b, a = 255;
    if (sc == 1) {
      r = g = b = s[0];
    } else if (sc == 2) {
      r = g = b = s[0];
      a = s[1];
    } else { // 3 or 4
      r = s[0];
      g = s[1];
      b = s[2];
      if (sc == 4)
        a = s[3];
    }
    // write destination
    if (dc == 1) {
      d[0] = lum(r, g, b);
    } else if (dc == 2) {
      d[0] = lum(r, g, b);
      d[1] = a;
    } else { // 3 or 4
      d[0] = r;
      d[1] = g;
      d[2] = b;
      if (dc == 4)
        d[3] = a;
    }
  }
  return out;
}

// ── file extension helper ────────────────────────────────────────────────────

std::string image_file_extension(const std::string &path) {
  std::string::size_type dot = path.find_last_of('.');
  std::string::size_type slash = path.find_last_of("/\\");
  if (dot == std::string::npos || (slash != std::string::npos && dot < slash))
    return "";
  std::string ext = path.substr(dot + 1);
  std::transform(ext.begin(), ext.end(), ext.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext;
}

// ── image_file_io lookups, in the app's own handlers ────────────────────────
// (app::image_handlers(); app's constructor registers the defaults. They used to be one
// process-wide list, filled on first use.)

image_file_io::ptr image_file_io::for_read(app &ctx, const std::string &path) {
  for (const auto &h : ctx.image_handlers().all())
    if (h->can_read(path))
      return h;
  return ptr();
}

image_file_io::ptr image_file_io::for_write_ext(app &ctx, const std::string &ext) {
  std::string e = ext;
  std::transform(e.begin(), e.end(), e.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  // Last registered wins (a fast-path handler registered after the catch-all
  // overrides it for the extensions it declares).
  const auto h = ctx.image_handlers().for_extension(e);
  return h.empty() ? ptr() : h.back();
}

std::vector<std::string> image_file_io::known_extensions(app &ctx) {
  std::vector<std::string> out;
  for (const auto &h : ctx.image_handlers().all())
    for (const auto &e : h->extensions())
      if (std::find(out.begin(), out.end(), e) == out.end())
        out.push_back(e);
  return out;
}

// ── free-function I/O + static load/save ─────────────────────────────────────

image read_image(app &ctx, const std::string &path) {
  image_file_io::ptr h = image_file_io::for_read(ctx, path);
  if (!h)
    throw std::runtime_error("cvc::read_image: no handler can read '" + path + "'");
  return h->read(path);
}

void write_image(app &ctx, const image &img, const std::string &path, int quality) {
  const std::string ext = image_file_extension(path);
  // Candidates in write-priority order: last registered first (the same
  // last-wins rule as for_write_ext), earlier registrations as fallbacks. A
  // handler signals "can't encode this" by throwing — e.g. magick_image_io on
  // an ImageMagick built without the target format's delegate — and the next
  // candidate gets its chance (the stb encoder for png/jpg/bmp/tga), so a
  // crippled preferred writer degrades to another encoder instead of an error.
  // A copy of the table's pointers, so a handler runs outside its lock (it may re-enter I/O).
  std::vector<image_file_io::ptr> candidates = ctx.image_handlers().for_extension(ext);
  std::reverse(candidates.begin(), candidates.end());
  if (candidates.empty())
    throw std::runtime_error("cvc::write_image: no handler writes '." + ext + "'");
  std::string errors;
  for (const auto &h : candidates) {
    try {
      h->write(img, path, quality);
      return;
    } catch (const std::exception &e) {
      if (!errors.empty())
        errors += "; ";
      errors += h->id() + ": " + e.what();
    }
  }
  throw std::runtime_error("cvc::write_image: every handler for '." + ext + "' failed (" + errors +
                           ")");
}

image image::load(app &ctx, const std::string &path) { return read_image(ctx, path); }

void image::save(app &ctx, const std::string &path) const { write_image(ctx, *this, path, 90); }

void image::save(app &ctx, const std::string &path, int quality) const {
  write_image(ctx, *this, path, quality);
}

} // namespace cvc

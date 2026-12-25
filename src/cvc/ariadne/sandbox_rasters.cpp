/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// sandbox_rasters.cpp — see the header: a sandboxed application's rasters, painted in its process
// and shown in the shell (ARIADNE_SHELL_SH17.md SH17d-5).

#include <algorithm>
#include <cvc/ariadne/sandbox_rasters.h>
#include <cvc/ariadne/stream/raster.h>
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream_intrinsics.h>
#include <cvc/state/state.h>
#include <cvc/state/state_volume_codec.h> // sandbox_buffer_caps: a picture's caps
#include <iterator>
#include <map>
#include <mutex>
#include <vector>

namespace cvc::ariadne {

namespace se = cvc::state_exec;
namespace sx = cvc::ariadne::stream;

namespace {

// The verbs a sandbox process binds itself, sorted.
constexpr std::string_view kOwnVerbs[] = {"raster-close",  "raster-fill", "raster-grid",
                                          "raster-key",    "raster-open", "raster-paint",
                                          "raster-publish"};
// How many of a raster's frames the sender holds between batches; one that missed more sends a
// key frame of its pixels instead.
constexpr std::size_t kRasterRing = 8;
constexpr std::string_view kRasterKinds[] = {"raster", "raster-closed", "raster-end",
                                             "raster-frame"};

se::value_t field(const se::value_t &msg, const char *key) {
  if (const auto *d = std::get_if<se::dict_ptr>(&msg.v); d && *d)
    for (const auto &[k, v] : **d)
      if (k == key)
        return v;
  return se::value_t();
}
std::string text(const se::value_t &v) {
  const auto *s = std::get_if<std::string>(&v.v);
  return s ? *s : std::string();
}
std::int64_t integer(const se::value_t &v) {
  if (const auto *i = std::get_if<std::int64_t>(&v.v))
    return *i;
  return 0;
}
bool path_under(const std::string &path, const std::string &scope) {
  return path == scope ||
         (path.size() > scope.size() && path.compare(0, scope.size(), scope) == 0 &&
          path[scope.size()] == cvc::state::SEPARATOR[0]);
}

} // namespace

bool sandbox_own_verb(std::string_view verb) {
  return std::binary_search(std::begin(kOwnVerbs), std::end(kOwnVerbs), verb);
}

bool sandbox_raster_kind(std::string_view kind) {
  return std::find(std::begin(kRasterKinds), std::end(kRasterKinds), kind) !=
         std::end(kRasterKinds);
}

// --- the sandbox process's side ------------------------------------------------------------------

struct SandboxRasterSender::Impl {
  se::document_scope &doc;
  Send send;
  // Each raster it told the shell of, by token. It is the same raster while its object, its size
  // and its count of frames agree; otherwise one closed and another opened on its token.
  struct Raster {
    const sx::raster_stream *raster = nullptr;
    int w = 0, h = 0;
    std::shared_ptr<sx::subscription> sub;
    std::uint32_t sent = 0; // the last frame the shell has
    bool behind = false;    // frames went missing: a key frame of its pixels goes next
  };
  std::map<std::string, Raster> rasters;
  bool waiting = false; // a batch went, and its raster-ack has not come
  std::string served;   // the raster a batch served last: the next starts after it
  Stats stats;

  Impl(se::document_scope &d, Send s) : doc(d), send(std::move(s)) {}

  // One frame, as parts of at most kSandboxRasterPart bytes.
  void frame(std::vector<se::value_t> &out, const std::string &token, const std::uint8_t *data,
             std::size_t size) {
    std::size_t at = 0;
    do {
      const std::size_t n = std::min(kSandboxRasterPart, size - at);
      out.push_back(se::make_dict({{"k", se::value_t("raster-frame")},
                                   {"token", se::value_t(token)},
                                   {"bytes", se::value_t(se::bytes_value{std::string(
                                                 reinterpret_cast<const char *>(data) + at, n)})},
                                   {"more", se::value_t(at + n < size)}}));
      at += n;
    } while (at < size);
    ++stats.frames;
    stats.bytes += size;
  }

  void batch() {
    if (waiting)
      return;
    std::map<std::string, sx::raster_stream *> open;
    for_each_document_raster(&doc, [&](sx::raster_stream &r) { open.emplace(r.token(), &r); });
    std::vector<se::value_t> out;
    // Those closed, or closed and opened again on their token.
    for (auto it = rasters.begin(); it != rasters.end();) {
      const auto o = open.find(it->first);
      const Raster &was = it->second;
      if (o != open.end() && o->second == was.raster && o->second->width() == was.w &&
          o->second->height() == was.h && o->second->frames() >= was.sent) {
        ++it;
        continue;
      }
      out.push_back(
          se::make_dict({{"k", se::value_t("raster-closed")}, {"token", se::value_t(it->first)}}));
      it = rasters.erase(it);
    }
    // Those opened.
    for (const auto &[token, r] : open) {
      if (rasters.count(token))
        continue;
      Raster n;
      n.raster = r;
      n.w = r->width();
      n.h = r->height();
      n.sub = r->stream().channel().subscribe(sx::deliver_mode::ring, kRasterRing);
      n.behind = !n.sub || r->frames() > 0; // what it published before goes as a key frame
      rasters.emplace(token, std::move(n));
      out.push_back(se::make_dict({{"k", se::value_t("raster")},
                                   {"token", se::value_t(token)},
                                   {"w", se::value_t(static_cast<std::int64_t>(r->width()))},
                                   {"h", se::value_t(static_cast<std::int64_t>(r->height()))}}));
    }
    // Their frames, each raster in turn from the one after the last served, up to the batch's
    // bytes (a key frame larger than that goes alone).
    std::size_t bytes = 0;
    bool any = false;
    const auto fits = [&](std::size_t n) { return !any || bytes + n <= kSandboxRasterBatch; };
    std::vector<std::string> order;
    for (const auto &[token, r] : rasters)
      order.push_back(token);
    std::rotate(order.begin(), std::upper_bound(order.begin(), order.end(), served), order.end());
    for (const std::string &token : order) {
      Raster &r = rasters.at(token);
      sx::raster_stream &live = *open.at(token);
      sx::frame_ptr f;
      while (r.sub && r.sub->try_pop(f)) {
        if (r.behind || !f)
          continue; // its pixels go instead
        sx::raster_frame_view v;
        if (!sx::decode_raster_frame(f->data, f->size, v) || v.number <= r.sent)
          continue;
        if ((!v.key && v.number != r.sent + 1) || f->size > sx::raster_frame_max(r.w, r.h) ||
            !fits(f->size)) {
          r.behind = true;
          continue;
        }
        frame(out, token, f->data, f->size);
        r.sent = v.number;
        bytes += f->size;
        any = true;
      }
      if (!r.behind && r.sent < live.frames())
        r.behind = true; // the ring lost what it published last
      if (r.behind && live.frames() > r.sent) {
        const std::vector<std::uint8_t> key = sx::encode_raster_frame(
            live.pixels(), r.w, r.h, live.frames(), true, {sx::raster_rect{0, 0, r.w, r.h}});
        if (!fits(key.size()))
          continue; // the next batch
        frame(out, token, key.data(), key.size());
        ++stats.keys;
        r.sent = live.frames();
        r.behind = false;
        bytes += key.size();
        any = true;
      }
      served = token;
    }
    if (out.empty())
      return;
    out.push_back(se::make_dict({{"k", se::value_t("raster-end")}}));
    for (const se::value_t &m : out)
      if (!send(m))
        return; // the pipe is gone
    waiting = true;
    ++stats.batches;
  }
};

SandboxRasterSender::SandboxRasterSender(se::document_scope &doc, Send send)
    : m_(std::make_unique<Impl>(doc, std::move(send))) {}

SandboxRasterSender::~SandboxRasterSender() = default;

void SandboxRasterSender::send() { m_->batch(); }

void SandboxRasterSender::on_ack() { m_->waiting = false; }

SandboxRasterSender::Stats SandboxRasterSender::stats() const { return m_->stats; }

// --- the shell's side ----------------------------------------------------------------------------

struct SandboxRasterRelays::Impl {
  cvc::app &app;
  std::string sub;
  struct Relay {
    std::unique_ptr<sx::raster_relay> relay;
    std::string parts; // the frame whose parts are coming
  };
  std::map<std::string, Relay> relays;
  std::uint64_t room = ~std::uint64_t{0};
  Stats stats;

  Impl(cvc::app &a, std::string s) : app(a), sub(std::move(s)) {}

  std::uint64_t bytes() const {
    std::uint64_t n = 0;
    for (const auto &[token, r] : relays)
      n += static_cast<std::uint64_t>(r.relay->width()) * r.relay->height() * 4;
    return n;
  }

  bool refuse(std::string &why, std::string text) {
    why = std::move(text);
    ++stats.refused;
    stats.last_refusal = why;
    return false;
  }

  bool open(const se::value_t &msg, std::string &why) {
    const std::string token = text(field(msg, "token"));
    const std::int64_t w = integer(field(msg, "w")), h = integer(field(msg, "h"));
    // <root>.streams.<id>, the root under the application's scope, as raster-open makes it there.
    const std::string mid = std::string(cvc::state::SEPARATOR) + "streams" + cvc::state::SEPARATOR;
    const std::size_t at = token.rfind(mid);
    if (at == std::string::npos || at + mid.size() >= token.size())
      return refuse(why, "a raster's token '" + token + "' is no stream's");
    const std::string root = token.substr(0, at), id = token.substr(at + mid.size());
    if (!path_under(root, sub) || sx::stream::registry_key(root, id) != token)
      return refuse(why, "the raster '" + token + "' is not under its application ('" + sub + "')");
    const cvc::buffer_caps caps = cvc::sandbox_buffer_caps();
    if (w < 1 || h < 1 || static_cast<std::uint64_t>(w) > caps.max_side ||
        static_cast<std::uint64_t>(h) > caps.max_side ||
        static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) > caps.max_pixels)
      return refuse(why, "the raster '" + token + "' is " + std::to_string(w) + " x " +
                             std::to_string(h) + ": at most " + std::to_string(caps.max_side) +
                             " a side and " + std::to_string(caps.max_pixels) + " pixels");
    if (relays.count(token))
      return refuse(why, "the raster '" + token + "' is open already");
    if (relays.size() >= kSandboxRastersMax)
      return refuse(why, "more than " + std::to_string(kSandboxRastersMax) + " rasters at once");
    const std::uint64_t canvas = static_cast<std::uint64_t>(w) * static_cast<std::uint64_t>(h) * 4;
    if (canvas > room)
      return refuse(why, "the raster '" + token + "' needs " + std::to_string(canvas >> 10) +
                             " KiB, more than is left of its memory cap");
    std::string no;
    std::unique_ptr<sx::raster_relay> relay =
        sx::raster_relay::open(app, root, id, static_cast<int>(w), static_cast<int>(h), &no);
    if (!relay)
      return refuse(why, "the raster '" + token + "': " + no);
    relays[token].relay = std::move(relay);
    room = canvas > room ? 0 : room - canvas;
    return true;
  }

  bool frame(const se::value_t &msg, std::string &why) {
    const std::string token = text(field(msg, "token"));
    const auto it = relays.find(token);
    if (it == relays.end())
      return refuse(why, "a frame of no open raster ('" + token + "')");
    Relay &r = it->second;
    const se::value_t part = field(msg, "bytes");
    const auto *b = std::get_if<se::bytes_value>(&part.v);
    if (!b) {
      r.parts.clear();
      return refuse(why, "a frame of the raster '" + token + "' with no bytes");
    }
    if (b->data.size() > kSandboxRasterPart ||
        r.parts.size() + b->data.size() >
            sx::raster_frame_max(r.relay->width(), r.relay->height())) {
      r.parts.clear();
      return refuse(why, "a frame of the raster '" + token + "' larger than a frame of it takes");
    }
    r.parts += b->data;
    if (field(msg, "more").is_truthy())
      return true;
    std::string whole;
    whole.swap(r.parts);
    std::string no;
    if (!r.relay->push(reinterpret_cast<const std::uint8_t *>(whole.data()), whole.size(), &no))
      return refuse(why, "a frame of the raster '" + token + "': " + no);
    ++stats.frames;
    return true;
  }
};

SandboxRasterRelays::SandboxRasterRelays(cvc::app &app, std::string sub)
    : m_(std::make_unique<Impl>(app, std::move(sub))) {}

SandboxRasterRelays::~SandboxRasterRelays() = default;

bool SandboxRasterRelays::take(const std::string &kind, const se::value_t &msg, std::string &why) {
  if (kind == "raster")
    return m_->open(msg, why);
  if (kind == "raster-frame")
    return m_->frame(msg, why);
  if (kind == "raster-closed") {
    m_->relays.erase(text(field(msg, "token")));
    return true;
  }
  if (kind == "raster-end") {
    ++m_->stats.batches;
    return true;
  }
  return m_->refuse(why, "a raster message it does not take (" + kind + ")");
}

void SandboxRasterRelays::poll() {
  for (auto &[token, r] : m_->relays)
    r.relay->poll();
}

void SandboxRasterRelays::set_room(std::uint64_t bytes) { m_->room = bytes; }

std::uint64_t SandboxRasterRelays::bytes() const { return m_->bytes(); }

std::size_t SandboxRasterRelays::count() const { return m_->relays.size(); }

SandboxRasterRelays::Stats SandboxRasterRelays::stats() const { return m_->stats; }

} // namespace cvc::ariadne

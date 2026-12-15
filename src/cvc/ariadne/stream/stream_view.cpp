/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// stream_view's GL-free frame pull and the terminal widget — see
// inc/cvc/ariadne/stream/stream_view.h.

#include <chrono>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/stream/frame.h>
#include <cvc/ariadne/stream/stream_channel.h>
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/ariadne/stream/stream_view.h>
#include <cvc/ariadne/stream/to_image.h>
#include <cvc/ariadne/widget.h>
#include <cvc/core/app.h>
#include <cvc/image/image.h>
#include <exception>
#include <utility>

namespace cvc {
namespace ariadne {
namespace stream {

namespace {
double steady_s() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

bool next_frame_image(subscription &sub, std::int64_t &last_seq, cvc::image &out) {
  const frame_ptr f = sub.latest(); // non-destructive, lock-free (an atomic load)
  if (!f || f->seq == last_seq)
    return false; // nothing yet, or the frame already consumed
  last_seq = f->seq;
  try {
    out = to_image(f); // aliases the frame bytes and co-owns its keepalive (no copy)
  } catch (const std::exception &) {
    return false; // not losslessly aliasable; last_seq has moved on, so it is not retried
  }
  return true;
}

stream_view_puller::stream_view_puller(cvc::app &app) : app_(app) {}

stream_view_puller::~stream_view_puller() {
  // Free each still-live channel's subscriber slot promptly; a gone channel needs nothing.
  for (auto &[key, s] : slots_)
    if (s.sub)
      if (const stream_registry::live l = stream_registry::for_app(app_).find(s.token);
          l.channel && l.install == s.install)
        l.channel->unsubscribe(s.sub);
}

void stream_view_puller::set_decoder(const std::string &codec, frame_decoder decode) {
  if (decode)
    decoders_[codec] = std::move(decode);
  else
    decoders_.erase(codec);
}

bool stream_view_size(const Value &props, float &w, float &h) {
  w = 256.0f;
  h = 0.0f;
  const Value *v = props.find("size");
  if (v && v->is_seq()) {
    if (v->items.size() == 2) {
      const double bw = v->items[0].as_double(0.0), bh = v->items[1].as_double(0.0);
      if (bw > 0.0 && bh > 0.0) { // (NaN fails these too)
        w = static_cast<float>(bw);
        h = static_cast<float>(bh);
        return true;
      }
    }
    return false;
  }
  const double d = v ? v->as_double(256.0) : 256.0;
  if (d > 0.0)
    w = static_cast<float>(d);
  return false;
}

bool stream_view_puller::pull(const std::string &key, const std::string &token, cvc::image &out) {
  slot &s = slots_[key];
  // Reconcile to the CURRENT channel for `token`: the lookup is cheap, and it is what lets the view
  // follow a token switch or a close/reopen under the same token instead of freezing on a dead
  // subscription (whose latest() keeps returning the last frame).
  // A stream closed and opened again under its token is a new install, even when its channel lands
  // at the old one's address.
  const stream_registry::live now = stream_registry::for_app(app_).find(token);
  if (s.sub && (s.token != token || s.install != now.install)) {
    // Release the old subscription: unsubscribe only if its token still names the install it was
    // made against (a closed or reopened one needs no unsubscribe; dropping the ref suffices).
    if (const stream_registry::live old = stream_registry::for_app(app_).find(s.token);
        old.channel && old.install == s.install)
      old.channel->unsubscribe(s.sub);
    s.sub.reset();
    s.bound = nullptr;
    s.install = 0;
    s.last_seq = -1;
  }
  if (!s.sub && now.channel) { // (re)bind; until the stream opens, none: retried next frame
    s.sub = now.channel->subscribe(deliver_mode::latest);
    s.bound = s.sub ? now.channel : nullptr;
    s.install = s.sub ? now.install : 0;
    s.token = token;
    s.last_seq = -1;
    s.frame_s = -1.0;
  }
  if (!s.sub)
    return false;

  const auto dec = decoders_.find(s.bound->format().codec);
  if (dec == decoders_.end()) {
    const std::int64_t seen = s.last_seq;
    const bool got = next_frame_image(*s.sub, s.last_seq, out);
    if (s.last_seq != seen)
      s.frame_s = steady_s();
    return got;
  }
  const frame_ptr f = s.sub->latest();
  if (!f || f->seq == s.last_seq)
    return false;
  s.last_seq = f->seq; // a frame that fails to decode is not retried every frame either
  s.frame_s = steady_s();
  return dec->second(f->data, f->size, out);
}

double stream_view_puller::since_frame_s(const std::string &key) const {
  const auto it = slots_.find(key);
  if (it == slots_.end() || it->second.frame_s < 0.0)
    return -1.0;
  return steady_s() - it->second.frame_s;
}

} // namespace stream

std::shared_ptr<stream::stream_view_puller> register_stream_view_widget(FtxuiBackend &backend,
                                                                        cvc::app &app) {
  auto puller = std::make_shared<stream::stream_view_puller>(app);
  backend.register_widget(
      app, "stream_view",
      [&backend, puller](const std::string &current, const Widget &w) -> CustomEdit {
        // A bound value (a switchable token in state) wins over the static `stream:` prop.
        const std::string token = !current.empty() ? current : w.props.str("stream");
        float bw = 0.0f, bh = 0.0f;
        const bool box = stream::stream_view_size(w.props, bw, bh);
        if (token.empty())
          return {}; // nothing addressed: draw nothing
        cvc::image frame;
        if (puller->pull(!w.id.empty() ? w.id : token, token, frame))
          backend.set_image(token, frame); // the newest frame, under the token's name
        // The live frame published above, or a still image the host set under the same name.
        if (!(box ? backend.draw_image_fit(token.c_str(), bw, bh)
                  : backend.draw_image(token.c_str(), bw)))
          backend.text_line(("[stream_view: " + token + " - no frame]").c_str());
        return {};
      });
  return puller;
}

} // namespace ariadne
} // namespace cvc

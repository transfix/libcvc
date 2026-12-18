/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <boost/any.hpp>
#include <chrono>
#include <cvc/ariadne/stream/frame_source.h>    // frame_source (start_producer)
#include <cvc/ariadne/stream/producer_thread.h> // producer_thread (start_producer)
#include <cvc/ariadne/stream/stream.h>
#include <cvc/ariadne/stream/stream_codec.h> // register_stream_data_types (stable descriptor type name)
#include <cvc/ariadne/stream/stream_registry.h>
#include <cvc/core/app.h>
#include <cvc/state/state_exec/async_scheduler.h> // post_message to the stream's scheduler
#include <cvc/state/state_exec/intrinsics.h>      // resolve_channel_key (§12 channel scoping)
#include <utility>

namespace cvc {
namespace ariadne {
namespace stream {

namespace {
std::int64_t steady_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}
} // namespace

stream::stream(app &ctx, std::string id) : ctx_(ctx), id_(std::move(id)) {}

std::string stream::registry_key(const std::string &root_path, const std::string &id) {
  // Canonical: <root_path>.streams.<id>, normalized (root_path empty => streams.<id>).
  std::string p = root_path.empty() ? std::string() : root_path + state::SEPARATOR;
  p += "streams";
  p += state::SEPARATOR;
  p += id;
  return state::normalize_path(p);
}

stream::~stream() {
  close();
  // Release the descriptor pins/handles, the pins leaf first (a pin_vector), so each node dies with
  // its ancestors alive. The channel's dtor close()s again (idempotent). The /streams/<id> node
  // stays in the tree, marked "closed".
  stats_node_ = state::handle();
  descriptor_ = state::handle();
  descriptor_pins_.clear();
}

namespace {
// The slabs a stream's pool holds: each subscriber's ring and the one it drains, and the
// producer's.
std::size_t pool_slabs(const stream_params &p) {
  const std::size_t n = p.expected_subscribers * (p.subscriber_depth + p.in_flight_per_subscriber) +
                        p.producer_working_set;
  return n == 0 ? 1 : n;
}
} // namespace

std::size_t stream::pool_bytes(const stream_params &p) {
  return p.format.frame_bytes() * pool_slabs(p);
}

std::unique_ptr<stream> stream::open(app &ctx, const stream_params &p) {
  const std::size_t slab_bytes = p.format.frame_bytes();
  if (slab_bytes == 0 || p.id.empty())
    return nullptr; // unsized format or missing id
  // id must be a single path segment: it is the leaf of the canonical key
  // <root_path>.streams.<id>, and a '.' in it would make the root/id boundary
  // ambiguous (registry_key("a.streams","b") == registry_key("a","streams.b")),
  // breaking the cross-scope collision-free guarantee.
  if (p.id.find(state::SEPARATOR) != std::string::npos)
    return nullptr;

  std::unique_ptr<stream> s(new stream(ctx, p.id));
  // Its events go to the opening program's group (STATE_EXEC_THREADED.md 4.9), else group 0.
  s->sched_ = p.scheduler ? p.scheduler : &ctx.exec_scheduler();
  s->scope_ = p.root_path;
  s->format_ = p.format;
  // §4.1 scoping. The registry key / descriptor path is the canonical
  // <root_path>.streams.<id>. The seq/evt event channels are scoped through the
  // SAME chroot resolver a (msg-recv ...) in this document uses, computed ONCE
  // here on the owner thread; the producer then posts these pre-resolved keys, so
  // producer and a same-scope receiver resolve to the identical string (and a
  // bottom-up `channels:` grant can bridge them across documents).
  s->token_ = registry_key(p.root_path, p.id);
  s->seq_channel_ = cvc::state_exec::resolve_channel_key(p.root_path, "streams." + p.id + ".seq");
  s->evt_channel_ = cvc::state_exec::resolve_channel_key(p.root_path, "streams." + p.id + ".evt");
  s->heartbeat_ns_ = p.heartbeat_hz > 0.0 ? static_cast<std::int64_t>(1.0e9 / p.heartbeat_hz) : 0;

  s->pool_ = frame_pool::create(slab_bytes, pool_slabs(p));
  s->channel_ = std::make_unique<stream_channel>(
      ctx, p.id, p.format, s->pool_, p.producer_working_set, p.in_flight_per_subscriber);

  if (!stream_registry::for_app(ctx).install(s->token_, s->channel_.get()))
    return nullptr; // token already live

  // Publish the descriptor node at the canonical scoped path <root_path>.streams.<id>
  // (== token_) on the owner thread. sharedChild with the whole dotted path pins
  // EVERY ancestor hop (root_path's segments + streams + id), because value()/data()
  // walk _parent via fullName()/childChanged (H1); a leaf-only pin would leave a
  // chrooted stream's ancestors exposed to a concurrent sweep.
  // Ensure format_desc has its stable, cross-ABI data-type name registered on this app before the
  // descriptor is written, so the descriptor node's data() replicates under a name peers agree on
  // (an unregistered type would fall back to the compiler-mangled typeid name). Idempotent.
  register_stream_data_types(ctx);

  // Its descriptor node, unless it keeps none (stream_params::descriptor): none in a sandbox
  // process's scope either, whose tree is that process's replica (SH17d-7c).
  if (p.descriptor && stream_registry::for_app(ctx).process_scope_of(p.root_path).empty()) {
    try {
      state &root = state::instance(ctx);
      state::state_ptr node = root.sharedChild(s->token_, &s->descriptor_pins_);
      // Materialize the freshly created descriptor node so a distributed-state observer attaches to
      // it BEFORE the first real write. A state setter emits its value/dataChanged signal before
      // the childChanged that makes the node observable (state.cpp), so without this the first
      // write (data() below) would land unobserved and never replicate — a remote peer would see
      // the lifecycle but not the format_desc. touch() fires childChanged with no content of its
      // own, so the descriptor writes that follow are all captured. (A node a peer only learns
      // about via a later snapshot still gets the descriptor through PR4's snapshot data() path.)
      node->touch();
      node->data(boost::any(p.format));
      node->value("live");
      state::state_ptr stats = node->sharedChild("stats", &s->descriptor_pins_);
      s->descriptor_ = state::handle(node);
      s->stats_node_ = state::handle(stats);
    } catch (...) {
      stream_registry::for_app(ctx).uninstall(s->token_, s->channel_.get());
      return nullptr;
    }
  }

  s->update_stats();
  s->live_ = true; // fully constructed: the "closed" teardown is now this stream's to post
  s->post_lifecycle("live");
  return s;
}

bool stream::retarget(cvc::state_exec::async_scheduler *from,
                      cvc::state_exec::async_scheduler *to) {
  std::lock_guard<std::mutex> lk(sched_mu_); // no post to `from` is in flight once it returns
  if (sched_ != from)
    return false;
  sched_ = to;
  return true;
}

cvc::state_exec::async_scheduler *stream::scheduler_for_test() {
  std::lock_guard<std::mutex> lk(sched_mu_);
  return sched_;
}

void stream::post_seq(std::int64_t seq) {
  pending_seq_.store(seq, std::memory_order_relaxed);
  if (heartbeat_ns_ <= 0) {
    std::lock_guard<std::mutex> lk(sched_mu_);
    sched_->post_message(seq_channel_, cvc::state_exec::value_t(static_cast<int64_t>(seq)));
    return;
  }
  const std::int64_t now = steady_now_ns();
  std::int64_t last = last_post_ns_.load(std::memory_order_relaxed);
  if (now - last < heartbeat_ns_)
    return; // throttle: coalesce; the payload carries the latest seq
  if (!last_post_ns_.compare_exchange_strong(last, now, std::memory_order_relaxed))
    return; // another poster won this window
  std::lock_guard<std::mutex> lk(sched_mu_);
  sched_->post_message(seq_channel_, cvc::state_exec::value_t(static_cast<int64_t>(
                                         pending_seq_.load(std::memory_order_relaxed))));
}

void stream::post_lifecycle(const char *lifecycle) {
  std::lock_guard<std::mutex> lk(sched_mu_);
  sched_->post_message(evt_channel_, cvc::state_exec::value_t(std::string(lifecycle)));
}

void stream::update_stats() {
  if (!stats_node_)
    return;
  stream_stats st;
  // Use the CHANNEL's count (= seq_), which includes both pool and external
  // (publish_external) publishes; pool_->total_published() would undercount a
  // producer that aliases its own buffers via publish_external.
  st.published = channel_ ? channel_->total_published() : 0;
  st.borrow_fail = pool_ ? pool_->total_borrow_fail() : 0;
  st.slabs_in_use = pool_ ? pool_->in_use() : 0;
  st.subscribers = channel_ ? channel_->subscriber_count() : 0;
  st.last_seq = channel_ ? channel_->last_seq() : -1;
  try {
    stats_node_->data(boost::any(st));
  } catch (...) {
    // best-effort telemetry
  }
}

void stream::start_producer(std::unique_ptr<frame_source> source, double hz) {
  // Owner-thread API (like close()/update_stats) — not the producer thread, and not concurrent with
  // close(). seq_cst here pairs with close()'s seq_cst exchange so the closed-check and the
  // re-check below bracket a racing close() rather than reading a stale relaxed value.
  if (closed_.load(std::memory_order_seq_cst) || !source || !channel_)
    return; // a closed (or never-opened) stream takes no producer
  // Reject a source whose frames can't fit the pool slab (a width/height/codec mismatch) up front,
  // so it fails loudly here instead of silently discarding every frame forever on the producer
  // thread. (frame_bytes()==0 — an unsized source — is also rejected.)
  const std::size_t need = source->frame_bytes();
  if (need == 0 || need > channel_->pool().slab_bytes())
    return;
  // Replace any existing producer: stop()+join the old one before dropping its source, so its tick
  // (which captured the old source) can never run against a freed source. The old source wakes
  // the old producer no more first (set_ready_callback).
  if (source_)
    source_->set_ready_callback({});
  if (producer_)
    producer_->stop();
  producer_.reset();
  source_ = std::move(source);

  // The tick runs on the dedicated producer thread. It is self-contained: acquire a slab
  // (non-blocking — drop at source when the pool is full, never stall), have the source fill it,
  // publish on the channel (which stamps the seq), and post the throttled seq heartbeat; again
  // while the source has another frame ready (a mic's backlog after a late tick;
  // frame_source::more), up to kMaxFramesPerTick. It captures raw `this`/source pointers, all of
  // which outlive the producer (close()/~stream join it first). Returns false only when the source
  // reports it is spent.
  frame_source *src = source_.get();
  producer_ = std::make_unique<producer_thread>(
      [this, src]() -> bool {
        constexpr int kMaxFramesPerTick = 16;
        for (int i = 0; i < kMaxFramesPerTick; ++i) {
          auto lease = channel_->pool().acquire();
          if (!lease.has_value())
            return true; // pool full: a slow consumer pinned every slab — drop, keep going
          const produced_frame pf = src->fill(lease->data, lease->cap);
          if (pf.bytes == 0) {
            channel_->pool().discard(*lease); // nothing produced this tick (or source spent)
            return !pf.stop;
          }
          const std::int64_t seq = channel_->publish(*lease, pf.bytes, pf.pts_seconds);
          post_seq(seq); // throttled heartbeat onto the pump (not every frame)
          if (pf.stop)
            return false;
          if (!src->more())
            break;
        }
        return true;
      },
      hz);
  // A source fed from outside (a browser's worklet mic) fills as its frames come, not only at the
  // ticks (frame_source::set_ready_callback; producer_thread::run_now).
  producer_thread *prod = producer_.get();
  source_->set_ready_callback([prod] { prod->run_now(); });
  producer_->start();
  // Defensive against a close() that raced in on another thread (the API is owner-thread, so this
  // should never trigger; it keeps a mis-threaded caller from leaving a producer publishing onto an
  // already-closed channel). If close() completed while producer_ was still null it stopped
  // nothing, so stop the one we just started.
  if (closed_.load(std::memory_order_seq_cst)) {
    source_->set_ready_callback({});
    producer_->stop();
    producer_.reset();
  }
}

void stream::close() {
  if (closed_.exchange(true))
    return;
  if (source_)
    source_->set_ready_callback({}); // it wakes the producer no more
  if (producer_)
    producer_->stop(); // JOIN the producer before the channel/pool it publishes into are torn down
  if (channel_)
    channel_->close(); // unblock parked ring consumers
  stream_registry::for_app(ctx_).uninstall(token_, channel_ ? channel_.get() : nullptr);
  // Only a stream that actually went live owns the "closed" transition on the
  // (id-shared) evt/seq channels + descriptor. A failed open() tears down
  // silently so it cannot disturb an already-live stream of the same id.
  if (!live_)
    return;
  // Flush the final seq the heartbeat throttle may have withheld, so a receiver
  // sees the last frame index before the "closed" event.
  if (pending_seq_.load(std::memory_order_relaxed) >= 0) {
    std::lock_guard<std::mutex> lk(sched_mu_);
    sched_->post_message(seq_channel_, cvc::state_exec::value_t(static_cast<int64_t>(
                                           pending_seq_.load(std::memory_order_relaxed))));
  }
  if (descriptor_) {
    try {
      descriptor_->value("closed");
    } catch (...) {
    }
  }
  post_lifecycle("closed");
}

} // namespace stream
} // namespace ariadne
} // namespace cvc

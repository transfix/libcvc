/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The relay's table of byte streams (docs/roadmap/RELAY_STREAMS.md, X8a). See
// inc/cvc/state/relay_streams.h.

#include <algorithm>
#include <condition_variable>
#include <cvc/state/relay_streams.h>
#include <deque>
#include <mutex>
#include <unordered_map>
#include <utility>

namespace cvc {

namespace {

std::int64_t steady_now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// What a queued frame takes besides its payload: the item, its strings and the deque's share.
constexpr std::uint64_t kItemOverhead = 128;

// REASON cut to kRelayStreamReasonMax bytes, at a UTF-8 character boundary.
std::string clip_reason(std::string reason) {
  if (reason.size() <= kRelayStreamReasonMax)
    return reason;
  std::size_t n = kRelayStreamReasonMax;
  while (n > 0 && (static_cast<unsigned char>(reason[n]) & 0xC0) == 0x80)
    --n;
  reason.resize(n);
  return reason;
}

} // namespace

const char *relay_stream_code_name(relay_stream_code code) noexcept {
  switch (code) {
  case relay_stream_code::done:
    return "done";
  case relay_stream_code::refused:
    return "refused";
  case relay_stream_code::flow:
    return "flow";
  case relay_stream_code::gone:
    return "gone";
  case relay_stream_code::limit:
    return "limit";
  case relay_stream_code::error:
    return "error";
  case relay_stream_code::none:
    break;
  }
  return "";
}

relay_stream_frame relay_stream_open(std::string stream_id, std::string room, std::string to_pid,
                                     std::string meta, std::uint32_t max_chunk) {
  relay_stream_frame f;
  f.type = relay_stream_frame::kind::open;
  f.stream_id = std::move(stream_id);
  f.room = std::move(room);
  f.to_pid = std::move(to_pid);
  f.meta = std::move(meta);
  f.max_chunk = max_chunk;
  return f;
}

relay_stream_frame relay_stream_credit(std::string stream_id, std::uint64_t bytes,
                                       std::string handshake) {
  relay_stream_frame f;
  f.type = relay_stream_frame::kind::credit;
  f.stream_id = std::move(stream_id);
  f.credit = bytes;
  f.handshake = std::move(handshake);
  return f;
}

relay_stream_frame relay_stream_data(std::string stream_id, std::uint64_t seq, std::string bytes) {
  relay_stream_frame f;
  f.type = relay_stream_frame::kind::data;
  f.stream_id = std::move(stream_id);
  f.seq = seq;
  f.bytes = std::move(bytes);
  return f;
}

relay_stream_frame relay_stream_close(std::string stream_id, relay_stream_code code,
                                      std::string reason) {
  relay_stream_frame f;
  f.type = relay_stream_frame::kind::close;
  f.stream_id = std::move(stream_id);
  f.code = code;
  f.reason = clip_reason(std::move(reason));
  return f;
}

// ── relay_stream_link ──

namespace {
// A queued item, as a file-local type: the deque's code stays out of the DLL's export table.
struct queued : relay_stream_link::item {
  explicit queued(relay_stream_link::item &&it) : relay_stream_link::item(std::move(it)) {}
};
} // namespace

struct relay_stream_link::queue {
  mutable std::mutex mu;
  std::condition_variable cv;
  std::deque<queued> items;
  std::uint64_t bytes = 0; // the cost of `items` and of the item being written
  std::size_t writing = 0; // items popped and not yet done
  bool closed = false;
};

relay_stream_link::relay_stream_link() : _q(new queue()) {}

relay_stream_link::~relay_stream_link() = default;

std::uint64_t relay_stream_link::cost_of(const relay_stream_frame &f) {
  return kItemOverhead + f.stream_id.size() + f.room.size() + f.to_pid.size() + f.from_pid.size() +
         f.meta.size() + f.handshake.size() + f.bytes.size() + f.reason.size();
}

bool relay_stream_link::push(item it) {
  if (it.cost == 0)
    it.cost = cost_of(it.frame);
  {
    std::lock_guard<std::mutex> lk(_q->mu);
    if (_q->closed)
      return false;
    _q->bytes += it.cost;
    _q->items.emplace_back(std::move(it));
  }
  _q->cv.notify_one();
  ensure_writer();
  return true;
}

bool relay_stream_link::pop(item &out) {
  std::unique_lock<std::mutex> lk(_q->mu);
  _q->cv.wait(lk, [this] { return _q->closed || !_q->items.empty(); });
  if (_q->closed)
    return false;
  out = std::move(static_cast<item &>(_q->items.front()));
  _q->items.pop_front();
  ++_q->writing;
  // The writer has it: it is no longer the stream's to hold (its cost stays until done()).
  if (out.meter && out.payload > 0)
    out.meter->queued.fetch_sub(out.payload, std::memory_order_relaxed);
  return true;
}

void relay_stream_link::done(const item &it) {
  std::lock_guard<std::mutex> lk(_q->mu);
  if (_q->writing > 0)
    --_q->writing;
  _q->bytes -= (std::min)(_q->bytes, it.cost);
}

std::uint64_t relay_stream_link::queued_bytes() const {
  std::lock_guard<std::mutex> lk(_q->mu);
  return _q->bytes;
}

std::size_t relay_stream_link::queued_frames() const {
  std::lock_guard<std::mutex> lk(_q->mu);
  return _q->items.size() + _q->writing;
}

std::uint64_t relay_stream_link::drop(const std::shared_ptr<relay_stream_meter> &meter) {
  std::lock_guard<std::mutex> lk(_q->mu);
  std::uint64_t dropped = 0;
  for (auto i = _q->items.begin(); i != _q->items.end();) {
    if (i->meter == meter) {
      if (i->payload > 0)
        meter->queued.fetch_sub(i->payload, std::memory_order_relaxed);
      dropped += i->payload;
      _q->bytes -= (std::min)(_q->bytes, i->cost);
      i = _q->items.erase(i);
    } else {
      ++i;
    }
  }
  return dropped;
}

void relay_stream_link::close() {
  std::deque<queued> dropped;
  {
    std::lock_guard<std::mutex> lk(_q->mu);
    _q->closed = true;
    dropped.swap(_q->items);
    _q->bytes = 0;
  }
  _q->cv.notify_all();
  for (const queued &it : dropped)
    if (it.meter && it.payload > 0)
      it.meter->queued.fetch_sub(it.payload, std::memory_order_relaxed);
}

bool relay_stream_link::closed() const {
  std::lock_guard<std::mutex> lk(_q->mu);
  return _q->closed;
}

// ── relay_streams ──

namespace {

struct stream_rec {
  std::string id;
  std::string room;
  std::string from_pid;
  std::string to_pid;
  relay_stream_link *opener = nullptr;
  relay_stream_link *receiver = nullptr;
  std::uint32_t max_chunk = 0;
  std::uint64_t granted = 0; // credit the receiver granted, in all
  std::uint64_t sent = 0;    // data the opener sent; never more than `granted`
  std::uint64_t next_seq = 0;
  std::uint64_t lost = 0; // data that found the receiver's link closed: never queued
  bool credited = false;
  bool closed = false; // out of the table
  std::int64_t opened_ns = 0;
  std::shared_ptr<relay_stream_meter> meter = std::make_shared<relay_stream_meter>();
  // The host's cap (relay_stream_verdict::rate): the credit passed on to the opener, what is held
  // back, and the bucket that lets it go (a second's worth at most, refilled continuously).
  // Without a cap `passed` is `granted`.
  std::uint64_t rate = 0;
  std::uint64_t passed = 0;
  std::uint64_t held = 0;
  double tokens = 0.0;
  std::int64_t tokens_ns = 0;
};

// An open that waits on the host's hook: its opener's link, pid and principal, and the open as it
// will be forwarded.
struct pending_open {
  relay_stream_link *link = nullptr;
  std::string pid;
  std::string principal;
  relay_stream_frame frame;
  std::int64_t asked_ns = 0;
};

// One connection's part in the table: its streams by id (both ways), how many it opened and how
// many were opened to it, its opens that wait on the host (by id, their tickets), and its bucket
// of opens (opens_per_minute, refilled continuously).
struct link_rec {
  std::unordered_map<std::string, std::shared_ptr<stream_rec>> streams;
  std::unordered_map<std::string, std::uint64_t> pending;
  std::size_t out = 0;
  std::size_t in = 0;
  double tokens = -1.0; // < 0: not filled yet
  std::int64_t tokens_ns = 0;
};

// A transport's finder, as a file-local type (kept out of the DLL's export table).
struct finder_rec {
  const void *owner = nullptr;
  relay_streams::link_finder find;
};

// A max held in an atomic, raised to V.
void raise_to(std::atomic<std::uint64_t> &max, std::uint64_t v) {
  std::uint64_t m = max.load(std::memory_order_relaxed);
  while (v > m && !max.compare_exchange_weak(m, v, std::memory_order_relaxed)) {
  }
}

std::string bytes_text(std::uint64_t n) {
  if (n >= (1u << 20) && n % (1u << 20) == 0)
    return std::to_string(n >> 20) + " MiB";
  if (n >= (1u << 10) && n % (1u << 10) == 0)
    return std::to_string(n >> 10) + " KiB";
  return std::to_string(n) + " bytes";
}

} // namespace

// Everything below runs with `mu` held, except deliver(). A link in `links` is live: its transport
// calls link_gone (which takes `mu`) before the link can go away, and its finder returns only live
// links. So is the link of an open in `pending`: link_gone drops it.
struct relay_streams::impl {
  relay_streams &self;
  mutable std::mutex mu;
  relay_stream_limits limits;
  relay_stream_admit admit;
  relay_stream_host_admit host_admit;
  relay_stream_host_forget host_forget;
  relay_stream_on_closed on_closed;
  std::vector<finder_rec> finders;
  std::unordered_map<relay_stream_link *, link_rec> links;
  std::unordered_map<std::uint64_t, pending_open> pending; // by ticket
  std::uint64_t next_ticket = 1;

  // What to tell the host once the lock is let go: the opens to ask it about, the tickets it
  // need no longer answer, and the streams that closed.
  struct ask {
    std::uint64_t ticket = 0;
    relay_stream_request request;
    std::string meta; // request.meta, once it is asked
  };
  struct mail {
    std::vector<ask> asks;
    std::vector<std::uint64_t> forgets;
    std::vector<relay_stream_closed> closed;
    relay_stream_host_admit host_admit;
    relay_stream_host_forget host_forget;
    relay_stream_on_closed on_closed;
  };
  std::vector<ask> asks;
  std::vector<std::uint64_t> forgets;
  std::vector<relay_stream_closed> closed;

  explicit impl(relay_streams &s) : self(s) {}

  mail take_mail() {
    mail m;
    m.asks.swap(asks);
    m.forgets.swap(forgets);
    m.closed.swap(closed);
    if (!m.asks.empty())
      m.host_admit = host_admit;
    if (!m.forgets.empty())
      m.host_forget = host_forget;
    if (!m.closed.empty())
      m.on_closed = on_closed;
    return m;
  }

  // Without the lock: ask the host about each open, tell it which tickets it need not answer, and
  // tell it of each close. A hook that throws refuses its open.
  void deliver(mail &m) {
    for (ask &a : m.asks) {
      a.request.meta = &a.meta;
      std::string failed;
      try {
        if (m.host_admit)
          m.host_admit(a.ticket, a.request);
        else
          failed = "the relay's hook went";
      } catch (const std::exception &e) {
        failed = e.what();
      } catch (...) {
        failed = "the relay's hook failed";
      }
      if (!failed.empty()) {
        relay_stream_verdict no;
        no.code = relay_stream_code::refused;
        no.reason = std::move(failed);
        self.answer_admit(a.ticket, no);
      }
    }
    for (const std::uint64_t t : m.forgets) {
      try {
        if (m.host_forget)
          m.host_forget(t);
      } catch (...) {
        // nothing waits on the ticket here either way
      }
    }
    for (const relay_stream_closed &c : m.closed) {
      try {
        if (m.on_closed)
          m.on_closed(c);
      } catch (...) {
        // the host's to report; the stream has closed either way
      }
    }
  }

  relay_stream_link *find(const std::string &pid) const {
    for (const finder_rec &f : finders)
      if (relay_stream_link *l = f.find ? f.find(pid) : nullptr)
        return l;
    return nullptr;
  }

  // Queue F on L. PAYLOAD (data bytes) is counted on S's meter while it is queued.
  void send(relay_stream_link &l, relay_stream_frame &&f, stream_rec *s = nullptr,
            std::uint64_t payload = 0) {
    relay_stream_link::item it;
    it.cost = relay_stream_link::cost_of(f);
    it.frame = std::move(f);
    if (s != nullptr && payload > 0) {
      it.meter = s->meter;
      it.payload = payload;
      // Counted before the push, so the writer's done() never finds less than it takes away.
      const std::uint64_t q =
          s->meter->queued.fetch_add(payload, std::memory_order_relaxed) + payload;
      raise_to(s->meter->peak, q);
      raise_to(self._peak_queued, q);
    }
    std::shared_ptr<relay_stream_meter> meter = it.meter;
    if (!l.push(std::move(it)) && meter) {
      meter->queued.fetch_sub(payload, std::memory_order_relaxed);
      s->lost += payload;
    }
  }

  // Answer an open on L with a close, without a stream.
  void refuse(relay_stream_link &l, const std::string &id, relay_stream_code code,
              std::string reason) {
    self._refused.fetch_add(1, std::memory_order_relaxed);
    relay_stream_frame f = relay_stream_close(id, code, std::move(reason));
    f.by_relay = true;
    send(l, std::move(f));
  }

  // Take S out of the table and tell its ends, except BY (the end that closed it), with CODE.
  // With KEEP_DATA (the opener's own close) the close follows the data queued for the receiver;
  // otherwise that data is dropped. Never by_relay: only refuse() answers an open that way.
  void close(const std::shared_ptr<stream_rec> &s, relay_stream_code code,
             const std::string &reason, const relay_stream_link *by, bool keep_data) {
    if (auto o = links.find(s->opener); o != links.end() && o->second.streams.erase(s->id) > 0)
      --o->second.out;
    if (auto r = links.find(s->receiver); r != links.end() && r->second.streams.erase(s->id) > 0)
      --r->second.in;
    s->closed = true;
    const std::uint64_t dropped = keep_data ? 0 : s->receiver->drop(s->meter);
    if (on_closed) {
      relay_stream_closed c;
      c.stream_id = s->id;
      c.room = s->room;
      c.from_pid = s->from_pid;
      c.to_pid = s->to_pid;
      c.bytes = s->sent - (std::min)(s->sent, s->lost + dropped);
      c.code = code;
      c.reason = reason;
      c.age_s = static_cast<double>(steady_now_ns() - s->opened_ns) * 1e-9;
      closed.push_back(std::move(c));
    }
    if (s->opener != by)
      send(*s->opener, relay_stream_close(s->id, code, reason));
    if (s->receiver != by)
      send(*s->receiver, relay_stream_close(s->id, code, reason));
    self._closed[static_cast<std::size_t>(code)].fetch_add(1, std::memory_order_relaxed);
  }

  // L holds more than the queue allows: it is not reading. Close every stream it is an end of,
  // so its queue drains, and keep its connection.
  void check_queue(relay_stream_link &l) {
    if (l.queued_bytes() <= limits.queue_max)
      return;
    const auto it = links.find(&l);
    if (it == links.end())
      return;
    std::vector<std::shared_ptr<stream_rec>> all;
    for (const auto &e : it->second.streams)
      all.push_back(e.second);
    const std::string why = "more than " + bytes_text(limits.queue_max) + " queued for a receiver";
    for (const auto &s : all)
      close(s, relay_stream_code::limit, why, nullptr, false);
  }

  // S's cap: its bucket refilled to NOW (a second's worth at most).
  static void refill(stream_rec &s, std::int64_t now) {
    const double cap = static_cast<double>(s.rate);
    s.tokens = (std::min)(cap, s.tokens + static_cast<double>(now - s.tokens_ns) * 1e-9 * cap);
    s.tokens_ns = now;
  }

  // Pass on to S's opener what its cap allows now of the credit held back.
  void pace(stream_rec &s, std::int64_t now) {
    if (s.rate == 0)
      return;
    refill(s, now);
    if (s.held == 0 || s.tokens < 1.0)
      return;
    const std::uint64_t n = (std::min)(s.held, static_cast<std::uint64_t>(s.tokens));
    s.held -= n;
    s.passed += n;
    s.tokens -= static_cast<double>(n);
    send(*s.opener, relay_stream_credit(s.id, n));
  }

  // Whether L may open one more stream now (its bucket of opens_per_minute), taking the open.
  bool take_open(link_rec &l) {
    const double cap = static_cast<double>(limits.opens_per_minute);
    const std::int64_t now = steady_now_ns();
    if (l.tokens < 0.0)
      l.tokens = cap;
    else
      l.tokens =
          (std::min)(cap, l.tokens + static_cast<double>(now - l.tokens_ns) * 1e-9 * cap / 60.0);
    l.tokens_ns = now;
    if (l.tokens < 1.0)
      return false;
    l.tokens -= 1.0;
    return true;
  }

  void on_open(relay_stream_link &link, const std::string &pid, const std::string &principal,
               relay_stream_frame &&f) {
    const std::string id = f.stream_id;
    if (id.size() != kRelayStreamIdBytes) {
      if (id.size() <= 4 * kRelayStreamIdBytes) // too long to be anyone's: answered with nothing
        refuse(link, id, relay_stream_code::error, "a stream id is 16 bytes");
      return;
    }
    link_rec &me = links[&link];
    if (me.streams.count(id) > 0 || me.pending.count(id) > 0)
      return refuse(link, id, relay_stream_code::error, "the stream id is in use");
    if (pid.empty())
      return refuse(link, id, relay_stream_code::refused,
                    "this connection does not hold its participant id");
    if (f.meta.size() > kRelayStreamMetaMax)
      return refuse(link, id, relay_stream_code::limit, "meta is over 4 KiB");
    const std::uint32_t max_chunk = f.max_chunk == 0 ? limits.chunk_max : f.max_chunk;
    if (max_chunk > limits.chunk_max)
      return refuse(link, id, relay_stream_code::limit,
                    "max_chunk is over the relay's " + bytes_text(limits.chunk_max));
    if (!take_open(me))
      return refuse(link, id, relay_stream_code::limit,
                    "over " + std::to_string(limits.opens_per_minute) + " opens a minute");
    if (me.out + me.pending.size() >= limits.streams_out)
      return refuse(link, id, relay_stream_code::limit,
                    std::to_string(limits.streams_out) + " streams open already");
    if (f.to_pid.empty() || f.to_pid == pid)
      return refuse(link, id, relay_stream_code::refused, "no one to send to");
    if (!admitted(link, pid, principal, f))
      return;
    f.max_chunk = max_chunk;
    if (!host_admit)
      return forward_open(link, pid, std::move(f), 0);
    // The host's say (RELAY_STREAMS.md §3), asked once the lock is let go. The open waits for it,
    // its id taken; one to a pid not connected now is refused without asking.
    relay_stream_link *to = find(f.to_pid);
    if (to == nullptr || to == &link || to->closed())
      return refuse(link, id, relay_stream_code::refused, f.to_pid + " is not connected");
    const std::uint64_t ticket = next_ticket++;
    ask a;
    a.ticket = ticket;
    a.request.room = f.room;
    a.request.from_pid = pid;
    a.request.to_pid = f.to_pid;
    a.request.from_principal = principal;
    a.meta = f.meta;
    asks.push_back(std::move(a));
    me.pending.emplace(id, ticket);
    pending_open p;
    p.link = &link;
    p.pid = pid;
    p.principal = principal;
    p.frame = std::move(f);
    p.asked_ns = steady_now_ns();
    pending.emplace(ticket, std::move(p));
  }

  // Whether the admit hook lets the open F from LINK (PID, PRINCIPAL) through; if not, the opener
  // is answered.
  bool admitted(relay_stream_link &link, const std::string &pid, const std::string &principal,
                const relay_stream_frame &f) {
    if (!admit)
      return true;
    relay_stream_request req;
    req.room = f.room;
    req.from_pid = pid;
    req.to_pid = f.to_pid;
    req.from_principal = principal;
    req.meta = &f.meta;
    std::string why;
    relay_stream_code verdict = relay_stream_code::refused;
    try {
      verdict = admit(req, why);
    } catch (const std::exception &e) {
      why = e.what();
    }
    if (verdict == relay_stream_code::none)
      return true;
    refuse(link, f.stream_id,
           verdict == relay_stream_code::limit ? verdict : relay_stream_code::refused,
           why.empty() ? std::string("not admitted") : why);
    return false;
  }

  // Forward the open F from LINK (whose pid is PID, its max_chunk settled) to its receiver, as a
  // stream capped at RATE data bytes a second (0: none), or refuse it.
  void forward_open(relay_stream_link &link, const std::string &pid, relay_stream_frame &&f,
                    std::uint64_t rate) {
    const std::string id = f.stream_id;
    relay_stream_link *to = find(f.to_pid);
    if (to == nullptr || to == &link || to->closed())
      return refuse(link, id, relay_stream_code::refused, f.to_pid + " is not connected");
    link_rec &me = links[&link];
    link_rec &them = links[to];
    if (them.streams.count(id) > 0)
      return refuse(link, id, relay_stream_code::refused, "the stream id is in use");
    if (them.in >= limits.streams_in)
      return refuse(link, id, relay_stream_code::limit,
                    f.to_pid + " has " + std::to_string(limits.streams_in) + " streams open");
    auto s = std::make_shared<stream_rec>();
    s->id = id;
    s->room = f.room;
    s->from_pid = pid;
    s->to_pid = f.to_pid;
    s->opener = &link;
    s->receiver = to;
    s->max_chunk = f.max_chunk;
    s->opened_ns = steady_now_ns();
    s->rate = rate;
    s->tokens = static_cast<double>(rate);
    s->tokens_ns = s->opened_ns;
    me.streams.emplace(id, s);
    ++me.out;
    them.streams.emplace(id, s);
    ++them.in;
    self._opened.fetch_add(1, std::memory_order_relaxed);
    f.from_pid = pid;
    send(*to, std::move(f));
    check_queue(*to);
  }

  // The host's VERDICT on the open TICKET names: forward it or refuse it. A yes goes through the
  // admit hook again, since the roster may have changed while the open waited. False when no
  // open waits on it.
  bool answer(std::uint64_t ticket, const relay_stream_verdict &verdict) {
    const auto it = pending.find(ticket);
    if (it == pending.end())
      return false;
    pending_open p = std::move(it->second);
    pending.erase(it);
    const std::string id = p.frame.stream_id;
    if (const auto l = links.find(p.link); l != links.end())
      l->second.pending.erase(id);
    if (verdict.code != relay_stream_code::none) {
      refuse(*p.link, id,
             verdict.code == relay_stream_code::limit ? verdict.code : relay_stream_code::refused,
             verdict.reason.empty() ? std::string("not admitted") : verdict.reason);
      return true;
    }
    if (admitted(*p.link, p.pid, p.principal, p.frame))
      forward_open(*p.link, p.pid, std::move(p.frame), verdict.rate);
    return true;
  }

  // The opens LINK made that wait on the host: forgotten (their tickets answer nothing, and the
  // host is told).
  void drop_pending(link_rec &l) {
    for (const auto &e : l.pending) {
      pending.erase(e.second);
      forgets.push_back(e.second);
    }
    l.pending.clear();
  }

  void on_frame(relay_stream_link &link, const std::string &pid, const std::string &principal,
                relay_stream_frame &&f) {
    if (f.type == relay_stream_frame::kind::open)
      return on_open(link, pid, principal, std::move(f));
    const auto me = links.find(&link);
    if (me == links.end())
      return;
    const auto found = me->second.streams.find(f.stream_id);
    if (found == me->second.streams.end()) {
      // An opener's close of an open that waits on the host takes it back; any other frame is one
      // that crossed its stream's close.
      const auto p = me->second.pending.find(f.stream_id);
      if (p != me->second.pending.end() && f.type == relay_stream_frame::kind::close) {
        pending.erase(p->second);
        forgets.push_back(p->second);
        me->second.pending.erase(p);
      }
      return;
    }
    const std::shared_ptr<stream_rec> s = found->second;
    switch (f.type) {
    case relay_stream_frame::kind::credit: {
      if (&link != s->receiver)
        return close(s, relay_stream_code::error, "credit comes from the receiver", nullptr, false);
      // sent <= passed <= granted always, and granted - sent <= window_max.
      if (f.credit > limits.window_max - (s->granted - s->sent))
        return close(s, relay_stream_code::limit,
                     "credit past the relay's " + bytes_text(limits.window_max) + " window",
                     nullptr, false);
      // The first credit may carry the receiver's half of the end-to-end handshake (X9), which the
      // relay passes on as it is; a later one carries none.
      if (f.handshake.size() > kRelayStreamMetaMax || (s->credited && !f.handshake.empty()))
        return close(s, relay_stream_code::limit,
                     "a handshake is the first credit's, at most 4 KiB", nullptr, false);
      s->granted += f.credit;
      s->credited = true;
      relay_stream_link &opener = *s->opener;
      if (s->rate > 0 && f.handshake.empty()) {
        s->held += f.credit; // the cap passes it on as it allows
        pace(*s, steady_now_ns());
        return check_queue(opener);
      }
      // Uncapped, or the credit that carries the handshake: it is the room for the opener's first
      // message, so it goes whole, and a cap counts it.
      if (s->rate > 0) {
        refill(*s, steady_now_ns());
        s->tokens -= static_cast<double>(f.credit);
      }
      s->passed += f.credit;
      send(opener, relay_stream_credit(s->id, f.credit, std::move(f.handshake)));
      return check_queue(opener);
    }
    case relay_stream_frame::kind::data: {
      const std::uint64_t n = f.bytes.size();
      if (&link != s->opener)
        return close(s, relay_stream_code::error, "data comes from the opener", nullptr, false);
      if (n == 0)
        return close(s, relay_stream_code::error, "an empty chunk", nullptr, false);
      if (n > s->max_chunk)
        return close(s, relay_stream_code::limit, "a chunk over max_chunk", nullptr, false);
      if (f.seq != s->next_seq)
        return close(s, relay_stream_code::error,
                     "data out of order: seq " + std::to_string(f.seq) + ", expected " +
                         std::to_string(s->next_seq),
                     nullptr, false);
      if (n > s->passed - s->sent)
        return close(s, relay_stream_code::flow, "data past the credit", nullptr, false);
      s->sent += n;
      ++s->next_seq;
      self._bytes.fetch_add(n, std::memory_order_relaxed);
      relay_stream_link &receiver = *s->receiver;
      send(receiver, std::move(f), s.get(), n);
      if (s->held > 0) {
        pace(*s, steady_now_ns());
        check_queue(*s->opener);
        if (s->closed)
          return;
      }
      return check_queue(receiver);
    }
    case relay_stream_frame::kind::close: {
      relay_stream_code code = f.code;
      if (code == relay_stream_code::none || code > relay_stream_code::error)
        code = relay_stream_code::error;
      return close(s, code, clip_reason(std::move(f.reason)), &link, &link == s->opener);
    }
    case relay_stream_frame::kind::open:
      break;
    }
  }
};

relay_streams::relay_streams(relay_stream_limits limits) : _impl(new impl(*this)) {
  _impl->limits = limits;
}

relay_streams::~relay_streams() = default;

relay_stream_limits relay_streams::limits() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->limits;
}

void relay_streams::set_limits(const relay_stream_limits &limits) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->limits = limits;
}

void relay_streams::set_admit(relay_stream_admit admit) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->admit = std::move(admit);
}

void relay_streams::set_host_admit(relay_stream_host_admit hook, relay_stream_host_forget forget) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->host_admit = std::move(hook);
  _impl->host_forget = std::move(forget);
}

bool relay_streams::answer_admit(std::uint64_t ticket, const relay_stream_verdict &verdict) {
  impl::mail m;
  bool waited = false;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    waited = _impl->answer(ticket, verdict);
    m = _impl->take_mail();
  }
  _impl->deliver(m);
  return waited;
}

void relay_streams::set_on_closed(relay_stream_on_closed on_closed) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->on_closed = std::move(on_closed);
}

void relay_streams::add_finder(const void *owner, link_finder finder) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  for (finder_rec &f : _impl->finders)
    if (f.owner == owner) {
      f.find = std::move(finder);
      return;
    }
  _impl->finders.push_back(finder_rec{owner, std::move(finder)});
}

void relay_streams::remove_finder(const void *owner) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  auto &v = _impl->finders;
  v.erase(
      std::remove_if(v.begin(), v.end(), [owner](const finder_rec &f) { return f.owner == owner; }),
      v.end());
}

void relay_streams::on_frame(relay_stream_link &link, const std::string &pid,
                             const std::string &principal, relay_stream_frame &&frame) {
  impl::mail m;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    _impl->on_frame(link, pid, principal, std::move(frame));
    m = _impl->take_mail();
  }
  _impl->deliver(m);
}

void relay_streams::link_gone(relay_stream_link &link) {
  impl::mail m;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    const auto it = _impl->links.find(&link);
    if (it == _impl->links.end())
      return;
    _impl->drop_pending(it->second);
    std::vector<std::shared_ptr<stream_rec>> all;
    for (const auto &e : it->second.streams)
      all.push_back(e.second);
    for (const auto &s : all)
      _impl->close(s, relay_stream_code::gone, "the other end's connection went", &link, false);
    _impl->links.erase(&link);
    m = _impl->take_mail();
  }
  _impl->deliver(m);
}

namespace {
// "5 s", or "250 ms".
std::string duration_text(std::chrono::milliseconds d) {
  const long long ms = static_cast<long long>(d.count());
  return ms % 1000 == 0 ? std::to_string(ms / 1000) + " s" : std::to_string(ms) + " ms";
}
} // namespace

std::size_t relay_streams::sweep() {
  impl::mail m;
  std::size_t n = 0;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    const std::int64_t now = steady_now_ns();
    const std::int64_t timeout =
        std::chrono::duration_cast<std::chrono::nanoseconds>(_impl->limits.credit_timeout).count();
    std::vector<std::shared_ptr<stream_rec>> overdue, capped;
    for (const auto &l : _impl->links)
      for (const auto &e : l.second.streams) {
        if (e.second->receiver != l.first)
          continue; // each stream once, at its receiver
        if (!e.second->credited && now - e.second->opened_ns > timeout)
          overdue.push_back(e.second);
        else if (e.second->held > 0)
          capped.push_back(e.second);
      }
    const std::string why = "no credit in " + duration_text(_impl->limits.credit_timeout);
    for (const auto &s : overdue)
      _impl->close(s, relay_stream_code::refused, why, nullptr, false);
    n += overdue.size();
    // Opens the host has not answered in time.
    const std::int64_t admit_timeout =
        std::chrono::duration_cast<std::chrono::nanoseconds>(_impl->limits.admit_timeout).count();
    std::vector<std::uint64_t> late;
    for (const auto &p : _impl->pending)
      if (now - p.second.asked_ns > admit_timeout)
        late.push_back(p.first);
    relay_stream_verdict no;
    no.code = relay_stream_code::refused;
    no.reason = "the relay did not decide in " + duration_text(_impl->limits.admit_timeout);
    for (const std::uint64_t t : late) {
      _impl->answer(t, no);
      _impl->forgets.push_back(t);
    }
    n += late.size();
    // The credit capped streams may have now.
    for (const auto &s : capped) {
      if (s->closed)
        continue; // by a queue check before it
      _impl->pace(*s, now);
      _impl->check_queue(*s->opener);
    }
    m = _impl->take_mail();
  }
  _impl->deliver(m);
  return n;
}

std::vector<relay_stream_report> relay_streams::reports() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  const std::int64_t now = steady_now_ns();
  std::vector<relay_stream_report> out;
  for (const auto &l : _impl->links)
    for (const auto &e : l.second.streams) {
      const stream_rec &s = *e.second;
      if (s.receiver != l.first)
        continue; // each stream once, at its receiver
      relay_stream_report r;
      r.stream_id = s.id;
      r.room = s.room;
      r.from_pid = s.from_pid;
      r.to_pid = s.to_pid;
      r.granted = s.granted;
      r.sent = s.sent;
      r.queued = s.meter->queued.load(std::memory_order_relaxed);
      r.queued_peak = s.meter->peak.load(std::memory_order_relaxed);
      r.rate = s.rate;
      r.held = s.held;
      r.credited = s.credited;
      r.age_s = static_cast<double>(now - s.opened_ns) * 1e-9;
      out.push_back(std::move(r));
    }
  return out;
}

std::size_t relay_streams::open_count() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  std::size_t n = 0;
  for (const auto &l : _impl->links)
    n += l.second.in;
  return n;
}

std::size_t relay_streams::pending_count() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->pending.size();
}

std::uint64_t relay_streams::total_closed(relay_stream_code code) const noexcept {
  const auto i = static_cast<std::size_t>(code);
  return i < 7 ? _closed[i].load() : 0;
}

} // namespace cvc

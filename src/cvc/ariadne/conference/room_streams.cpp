// room_streams.cpp — see the header: a client's relay byte streams, and the room-stream-* verbs.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <cvc/ariadne/ariadne.h> // register_action_intrinsics
#include <cvc/ariadne/conference/room_streams.h>
#include <cvc/ariadne/files.h> // picked_files: room-stream-file-send's file
#include <cvc/core/app.h>
#include <cvc/state/relay_stream_e2ee.h> // X9: the handshake, the stream's cipher
#include <cvc/state/state.h>
#include <cvc/state/state_device_key.h>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/builtins.h> // register_fn
#include <cvc/state/state_exec/data_job.h> // call_function: on-room-stream's handler
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h> // intrinsics_context
#include <cvc/state/state_exec/types.h>
#include <cvc/state/state_exec/value_cbor.h>
#include <deque>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <span>
#include <thread>
#include <unordered_map>
#include <utility>

#ifdef __EMSCRIPTEN__
#include <emscripten/eventloop.h>
#endif

namespace cvc {
namespace ariadne {
namespace conference {

namespace se = cvc::state_exec;

namespace {

// DSL values on the wire as room-call's are: typed CBOR, symbols as themselves.
const se::cbor_options kWire{nullptr, /*symbols=*/true};

std::string hex_of(const std::string &bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::string out;
  out.reserve(bytes.size() * 2);
  for (unsigned char c : bytes) {
    out += digits[c >> 4];
    out += digits[c & 15];
  }
  return out;
}

// The stream id a handle names; "" when it names none.
std::string id_of(const std::string &handle) {
  if (handle.size() != 3 + 2 * kRelayStreamIdBytes || handle.compare(0, 3, "rs:") != 0)
    return std::string();
  std::string id;
  id.reserve(kRelayStreamIdBytes);
  for (std::size_t i = 3; i < handle.size(); i += 2) {
    int v = 0;
    for (std::size_t k = i; k < i + 2; ++k) {
      const char c = handle[k];
      v <<= 4;
      if (c >= '0' && c <= '9')
        v |= c - '0';
      else if (c >= 'a' && c <= 'f')
        v |= c - 'a' + 10;
      else
        return std::string();
    }
    id += static_cast<char>(v);
  }
  return id;
}

std::string random_id() {
  std::random_device rd;
  std::string id(kRelayStreamIdBytes, '\0');
  for (std::size_t i = 0; i < id.size(); i += 4) {
    const std::uint32_t r = rd();
    for (std::size_t k = 0; k < 4 && i + k < id.size(); ++k)
      id[i + k] = static_cast<char>((r >> (8 * k)) & 0xff);
  }
  return id;
}

relay_stream_code code_named(const std::string &name) {
  for (relay_stream_code c :
       {relay_stream_code::done, relay_stream_code::refused, relay_stream_code::flow,
        relay_stream_code::gone, relay_stream_code::limit, relay_stream_code::error})
    if (name == relay_stream_code_name(c))
      return c;
  return relay_stream_code::none;
}

// A client's timers: each function runs once its time comes, unless it was cancelled first. One
// thread runs them all, started with the first; in a browser the page's event loop does. The
// thread holds the queue too, so a timer that lets the client go cannot pull it out from under
// the thread.
struct timer_queue {
  std::mutex mu;
  std::condition_variable cv;
  std::multimap<std::chrono::steady_clock::time_point, std::uint64_t> due;
  std::unordered_map<std::uint64_t, std::function<void()>> fns; // a cancelled one is not here
  std::uint64_t next = 1;
  bool stop = false;
  std::thread thread;

  // Take the function of `id` if it is still to run.
  std::function<void()> take(std::uint64_t id) {
    const auto it = fns.find(id);
    if (it == fns.end())
      return nullptr;
    std::function<void()> fn = std::move(it->second);
    fns.erase(it);
    return fn;
  }

#ifndef __EMSCRIPTEN__
  static void run(const std::shared_ptr<timer_queue> &q) {
    std::unique_lock<std::mutex> lk(q->mu);
    while (!q->stop) {
      if (q->due.empty()) {
        q->cv.wait(lk);
        continue;
      }
      const auto first = q->due.begin();
      if (first->first > std::chrono::steady_clock::now()) {
        q->cv.wait_until(lk, first->first);
        continue;
      }
      const std::uint64_t id = first->second;
      q->due.erase(first);
      if (std::function<void()> fn = q->take(id)) {
        lk.unlock();
        fn();
        fn = nullptr; // what it holds goes without the lock held
        lk.lock();
      }
    }
  }
#endif
};

// MS from now, clamped: past about 11 days a wait is as good as none.
int timer_ms(double seconds) {
  constexpr double kMaxSeconds = 1e6;
  return static_cast<int>(std::min(std::max(seconds, 0.0), kMaxSeconds) * 1000.0);
}

} // namespace

std::string stream_handle(const std::string &stream_id) {
  if (stream_id.size() != kRelayStreamIdBytes)
    return std::string();
  return "rs:" + hex_of(stream_id);
}

std::string stream_meta_wire(const std::string &meta, const std::string &tag,
                             const std::string &hello) {
  se::value_t m = se::make_dict();
  if (!meta.empty())
    se::set_field(m, "meta", se::make_bytes(meta));
  if (!tag.empty())
    se::set_field(m, "tag", se::value_t(tag));
  if (!hello.empty())
    se::set_field(m, "x9", se::make_bytes(hello));
  return se::encode_cbor(m);
}

bool parse_stream_meta(const std::string &wire, std::string &meta, std::string &tag,
                       std::string *hello) {
  meta.clear();
  tag.clear();
  if (hello)
    hello->clear();
  if (wire.empty())
    return true;
  se::value_t v;
  try {
    v = se::decode_cbor(wire);
  } catch (const std::exception &) {
    meta = wire;
    return false;
  }
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d) {
    meta = wire;
    return false;
  }
  for (const auto &[key, value] : **d)
    if (key != "meta" && key != "tag" && key != "x9") {
      meta = wire;
      return false;
    }
  const se::value_t *m = se::field(v, "meta");
  const se::value_t *t = se::field(v, "tag");
  const se::value_t *x = se::field(v, "x9");
  const se::bytes_value *mb = m ? std::get_if<se::bytes_value>(&m->v) : nullptr;
  const std::string *ts = t ? std::get_if<std::string>(&t->v) : nullptr;
  const se::bytes_value *xb = x ? std::get_if<se::bytes_value>(&x->v) : nullptr;
  if ((m && !mb) || (t && !ts) || (x && !xb)) {
    meta = wire;
    return false;
  }
  if (mb)
    meta = mb->data;
  if (ts)
    tag = *ts;
  if (xb && hello)
    *hello = xb->data;
  return true;
}

// ── room_stream_client ─────────────────────────────────────────────────────────────────────────

struct room_stream_client::impl : std::enable_shared_from_this<room_stream_client::impl> {
  impl(std::string r, std::string p) : room(std::move(r)), pid(std::move(p)) {}
  ~impl() {
    std::shared_ptr<timer_queue> q;
    {
      std::lock_guard<std::mutex> lk(timers_mu);
      q.swap(timers);
    }
    if (!q)
      return;
    std::thread t;
    {
      std::lock_guard<std::mutex> lk(q->mu);
      q->stop = true;
      q->fns.clear();
      t.swap(q->thread);
    }
    q->cv.notify_all();
    if (t.joinable()) {
      if (t.get_id() == std::this_thread::get_id())
        t.detach(); // a timer let the client go: its thread ends after it, holding the queue
      else
        t.join();
    }
  }

  // The client's timers (timer_queue): FN in MS, unless cancel() comes first.
  std::mutex timers_mu;
  std::shared_ptr<timer_queue> timers;
  std::uint64_t after(int ms, std::function<void()> fn) {
    std::shared_ptr<timer_queue> q;
    {
      std::lock_guard<std::mutex> lk(timers_mu);
      if (!timers)
        timers = std::make_shared<timer_queue>();
      q = timers;
    }
    std::uint64_t id = 0;
    {
      std::lock_guard<std::mutex> lk(q->mu);
      if (q->stop)
        return 0;
      id = q->next++;
      q->fns[id] = std::move(fn);
#ifdef __EMSCRIPTEN__
      struct due_one {
        std::weak_ptr<timer_queue> q;
        std::uint64_t id;
      };
      emscripten_set_timeout(
          [](void *p) {
            std::unique_ptr<due_one> d(static_cast<due_one *>(p));
            const std::shared_ptr<timer_queue> tq = d->q.lock();
            if (!tq)
              return;
            std::function<void()> fn;
            {
              std::lock_guard<std::mutex> lk(tq->mu);
              fn = tq->take(d->id);
            }
            if (fn)
              fn();
          },
          ms, new due_one{q, id});
#else
      q->due.emplace(std::chrono::steady_clock::now() + std::chrono::milliseconds(ms), id);
      if (!q->thread.joinable())
        q->thread = std::thread([q] { timer_queue::run(q); });
#endif
    }
    q->cv.notify_all();
    return id;
  }
  void cancel(std::uint64_t id) {
    std::shared_ptr<timer_queue> q;
    {
      std::lock_guard<std::mutex> lk(timers_mu);
      q = timers;
    }
    if (!q || id == 0)
      return;
    std::function<void()> fn;
    {
      std::lock_guard<std::mutex> lk(q->mu);
      fn = q->take(id);
    }
  }

  const std::string room, pid;

  // A stream's course. An encrypted one (X9) has two more steps before it is offered (receiver) or
  // open (opener): `verifying`, while the peer's hello waits for the device key the relay
  // publishes for the peer, and the receiver's `meta`, while it waits for the opener's first
  // message (the stream's header and the application's meta) for its first credit.
  enum class phase { opening, verifying, meta, offered, open, ended };
  // What came and has not been read: its plaintext, and what it took of the credit.
  struct chunk {
    std::string bytes;
    std::uint64_t wire = 0;
  };
  struct stream {
    std::string id, handle, peer, tag;
    bool opener = false;
    phase now = phase::opening;
    relay_stream_code code = relay_stream_code::none;
    std::string reason;
    bool end_read = false; // a read has found its end once
    // End to end (X9): this end's session, and the peer's hello while its key is looked for.
    std::unique_ptr<x9_session> x9;
    std::string peer_hello;
    int key_tries = 0;
    // The opener's. Credit is counted in what goes on the wire (an encrypted chunk's plaintext
    // and its overhead), sent in plaintext.
    std::string meta_wire;  // the open, for its retry
    std::string app_meta;   // encrypted: the stream's first message
    bool meta_sent = false; // encrypted: the first message went, and the next credit accepts
    std::uint32_t max_chunk = kStreamChunkDefault;
    bool retry = true;
    int tries = 0;
    std::uint64_t granted = 0, sent = 0, sent_wire = 0, seq = 0;
    open_done done; // until the receiver accepts, or the end
    // The receiver's: `received` and `waiting` in plaintext, the credit in wire bytes.
    std::string meta;
    bool final_in = false; // encrypted: the opener's last message came
    std::uint64_t window = 0, given = 0, received = 0, received_wire = 0, ungranted = 0,
                  next_seq = 0, waiting = 0;
    std::deque<chunk> inbox;
    std::size_t head = 0; // bytes of inbox.front() already read
  };

  // One watch: run serially, and never again once it has returned true. A change that comes
  // while it runs, on another thread or from within it (its own read can end the stream), runs it
  // again once it is through, rather than waiting on it.
  struct watcher {
    std::mutex mu;
    bool done = false, running = false, again = false;
    std::function<bool()> fn;
    bool run() {
      std::unique_lock<std::mutex> lk(mu);
      if (done)
        return true;
      if (running) {
        again = true;
        return false;
      }
      running = true;
      do {
        again = false;
        lk.unlock();
        const bool through = fn();
        lk.lock();
        done = through;
      } while (!done && again);
      running = false;
      return done;
    }
  };

  // What a change leaves to do once every lock is let go: watchers to run, opens to answer.
  struct after_change {
    std::vector<std::string> ids; // streams that changed ("" : an offer came)
    std::vector<std::pair<open_done, outcome>> answers;
  };

  // Lock order: send_mu, then mu. send_mu keeps one end's frames in the order they were made,
  // and the link (send) from going while a send uses it.
  mutable std::mutex send_mu;
  send_fn send;
  queued_fn queued;
  mutable std::mutex mu;
  // End to end (set_e2ee): this device's key, and the key the relay published for a pid.
  std::shared_ptr<const cvc::state_device_signer> signer;
  key_lookup_fn lookup;
  std::chrono::milliseconds key_wait{kStreamKeyWaitMs}, offer_wait{kStreamOfferWaitMs};
  std::unordered_map<std::string, std::shared_ptr<stream>> streams; // by id
  std::deque<std::string> offers;                                   // ids not taken yet
  std::set<std::string, std::less<>> reserved; // tags only take_offer(out, tag) takes (the host's)
  std::deque<std::string> ended;                                    // ids, oldest first
  std::map<std::uint64_t, std::pair<std::string, std::shared_ptr<watcher>>> watchers;
  std::uint64_t next_watch = 1;

  std::shared_ptr<stream> find(const std::string &id) const {
    const auto it = streams.find(id);
    return it == streams.end() ? nullptr : it->second;
  }

  // S ends (under mu): an open waiting for its answer gets one.
  void end(stream &s, relay_stream_code code, std::string reason, after_change &out) {
    if (s.now == phase::ended)
      return;
    if (s.x9)
      s.x9->wipe(); // its keys go with it; the device keys stay, for the fingerprint
    s.now = phase::ended;
    s.code = code;
    s.reason = std::move(reason);
    if (s.done) {
      outcome o;
      o.handle = s.handle;
      o.code = relay_stream_code_name(code);
      o.reason = s.reason;
      out.answers.emplace_back(std::move(s.done), std::move(o));
      s.done = nullptr;
    }
    ended.push_back(s.id);
    while (ended.size() > kStreamEndedKept) {
      const auto it = streams.find(ended.front());
      if (it != streams.end() && it->second->now == phase::ended)
        streams.erase(it);
      ended.pop_front();
    }
    out.ids.push_back(s.id);
  }

  // Send F through the link (under send_mu): false when it reached no connection.
  bool put(relay_stream_frame f) {
    if (!send)
      return false;
    try {
      return send(std::move(f)) > 0;
    } catch (const std::exception &) {
      return false;
    }
  }

  // Send FRAMES of stream ID (under send_mu, not mu); one that reaches no connection ends it.
  void put_all(const std::string &id, std::vector<relay_stream_frame> frames, after_change &out) {
    for (relay_stream_frame &f : frames)
      if (!put(std::move(f))) {
        std::lock_guard<std::mutex> lk(mu);
        if (const auto s = find(id))
          end(*s, relay_stream_code::gone, "this host has no link to its relay", out);
        return;
      }
  }

  void finish(after_change &out) {
    for (auto &[done, o] : out.answers)
      if (done)
        done(o);
    for (const std::string &id : out.ids)
      notify(id);
  }

  // Run ID's watchers; forget each that is through.
  void notify(const std::string &id) {
    std::vector<std::pair<std::uint64_t, std::shared_ptr<watcher>>> run;
    {
      std::lock_guard<std::mutex> lk(mu);
      for (const auto &[wid, w] : watchers)
        if (w.first == id)
          run.emplace_back(wid, w.second);
    }
    for (auto &[wid, w] : run)
      if (w->run()) {
        std::lock_guard<std::mutex> lk(mu);
        watchers.erase(wid);
      }
  }

  // Look S's peer's hello over (under mu): its key found and the hello good (true, and FRAMES has
  // what follows: the receiver's first credit, or the opener's first message), its key not
  // published yet (false, `wait`), or it ended (false; FRAMES has the close).
  bool check_hello(stream &s, std::vector<relay_stream_frame> &frames, bool &wait,
                   after_change &out) {
    wait = false;
    const std::string key = lookup ? lookup(s.peer) : std::string();
    std::string why;
    if (key.empty()) {
      if (++s.key_tries * kStreamKeyPollMs < key_wait.count()) {
        wait = true;
        return false;
      }
      why = "no device key is published for " + s.peer + " (an end-to-end stream checks it)";
    } else {
      why = s.x9->finish(s.peer_hello, key);
    }
    s.peer_hello.clear();
    if (why.empty() && !s.opener) {
      // Room for the opener's first message, the header and the application's meta. From here
      // the relay has had its first credit and waits for nothing, so this end does: the first
      // message and then the program's answer must come within offer_wait.
      s.now = phase::meta;
      s.given = kStreamMetaCredit;
      frames.push_back(relay_stream_credit(s.id, kStreamMetaCredit, s.x9->hello()));
      schedule_expiry(s.id);
      return true;
    }
    if (why.empty()) {
      std::string first = s.x9->header();
      first += s.x9->seal(s.app_meta, false);
      if (first.size() > s.granted - s.sent_wire)
        why = "the receiver's first credit leaves no room for the stream's meta";
      else {
        s.sent_wire += first.size();
        s.meta_sent = true;
        s.now = phase::opening;
        s.app_meta.clear();
        frames.push_back(relay_stream_data(s.id, s.seq++, std::move(first)));
        return true;
      }
    }
    frames.push_back(relay_stream_close(s.id, relay_stream_code::error, why));
    end(s, relay_stream_code::error, why, out);
    return false;
  }

  // Look S's peer's hello over again after a while; schedule_check keeps at it until its key is
  // published or key_wait passes.
  void schedule_check(const std::string &id) {
    std::weak_ptr<impl> w = weak_from_this();
    after(kStreamKeyPollMs, [w, id] {
      if (const auto i = w.lock())
        i->recheck(id);
    });
  }
  void recheck(const std::string &id) {
    after_change out;
    std::vector<relay_stream_frame> frames;
    bool wait = false;
    {
      std::lock_guard<std::mutex> sl(send_mu);
      {
        std::lock_guard<std::mutex> lk(mu);
        const auto s = find(id);
        if (!s || s->now != phase::verifying)
          return;
        check_hello(*s, frames, wait, out);
      }
      put_all(id, std::move(frames), out);
    }
    if (wait)
      schedule_check(id);
    finish(out);
  }

  // An encrypted offer whose first message has not come, or that the program has not taken, is
  // refused offer_wait after its handshake credit went (the relay has had its first credit, so it
  // waits for nothing).
  void schedule_expiry(const std::string &id) {
    std::weak_ptr<impl> w = weak_from_this();
    after(static_cast<int>(offer_wait.count()), [w, id] {
      const auto i = w.lock();
      if (!i)
        return;
      after_change out;
      {
        std::lock_guard<std::mutex> sl(i->send_mu);
        relay_stream_frame f;
        {
          std::lock_guard<std::mutex> lk(i->mu);
          const auto s = i->find(id);
          if (!s || (s->now != phase::meta && s->now != phase::offered))
            return;
          const std::string why = s->now == phase::meta
                                      ? "the stream's first message did not come in time"
                                      : "the offer was not taken in time";
          f = relay_stream_close(id, relay_stream_code::refused, why);
          i->end(*s, relay_stream_code::refused, why, out);
        }
        i->put(std::move(f));
      }
      i->finish(out);
    });
  }

  // The plaintext the opener may send on S now, in chunks of max_chunk, keeping room for the
  // encrypted stream's last message (under mu).
  std::uint64_t room_of(const stream &s) const {
    if (s.now != phase::open)
      return 0;
    const std::uint64_t credit = s.granted - s.sent_wire;
    if (!s.x9)
      return credit;
    // Whole chunks of max_chunk on the wire, then what is left after one more message's overhead.
    const std::uint64_t left = credit > kX9ChunkOverhead ? credit - kX9ChunkOverhead : 0;
    const std::uint64_t whole = left / s.max_chunk, rest = left % s.max_chunk;
    return whole * (s.max_chunk - kX9ChunkOverhead) +
           (rest > kX9ChunkOverhead ? rest - kX9ChunkOverhead : 0);
  }

  // The receiver read N bytes of S (under mu): the credit to grant now, or 0.
  std::uint64_t regrant(stream &s, std::uint64_t n) {
    s.ungranted += n;
    if (s.now != phase::open || s.ungranted == 0)
      return 0;
    if (s.ungranted < std::max<std::uint64_t>(s.window / 4, 1) && s.waiting > 0)
      return 0;
    const std::uint64_t g = s.ungranted;
    s.ungranted = 0;
    s.given += g;
    return g;
  }

  void resend_open(const std::string &id) {
    after_change out;
    {
      std::lock_guard<std::mutex> sl(send_mu);
      relay_stream_frame f;
      {
        std::lock_guard<std::mutex> lk(mu);
        const auto s = find(id);
        // Still waiting on its open: not one whose handshake has gone on since.
        if (!s || s->now != phase::opening || s->meta_sent || (s->x9 && s->x9->ready()))
          return;
        f = relay_stream_open(s->id, room, s->peer, s->meta_wire, s->max_chunk);
      }
      std::vector<relay_stream_frame> one;
      one.push_back(std::move(f));
      put_all(id, std::move(one), out);
    }
    finish(out);
  }
};

room_stream_client::room_stream_client(std::string room, std::string pid)
    : _impl(std::make_shared<impl>(std::move(room), std::move(pid))) {}

room_stream_client::~room_stream_client() { detach("the host left its relay"); }

const std::string &room_stream_client::room() const { return _impl->room; }
const std::string &room_stream_client::pid() const { return _impl->pid; }

void room_stream_client::attach(send_fn send, queued_fn queued) {
  std::lock_guard<std::mutex> sl(_impl->send_mu);
  _impl->send = std::move(send);
  _impl->queued = std::move(queued);
}

void room_stream_client::detach(const std::string &why) {
  {
    std::lock_guard<std::mutex> sl(_impl->send_mu);
    _impl->send = nullptr;
    _impl->queued = nullptr;
  }
  fail_all(why);
}

void room_stream_client::fail_all(const std::string &why) {
  impl::after_change out;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    std::vector<std::shared_ptr<impl::stream>> all;
    for (const auto &[id, s] : _impl->streams)
      all.push_back(s);
    for (const auto &s : all)
      _impl->end(*s, relay_stream_code::gone, why, out);
    _impl->offers.clear();
  }
  _impl->finish(out);
}

void room_stream_client::on_frame(cvc::relay_stream_frame &&f) {
  impl &m = *_impl;
  impl::after_change out;
  std::vector<relay_stream_frame> reply; // what this end answers with: a close, a credit, data
  std::string reply_id;
  bool retry = false, check = false;
  {
    std::lock_guard<std::mutex> lk(m.mu);
    const std::shared_ptr<impl::stream> s = m.find(f.stream_id);
    // The end of S: it closes here and tells the other end why.
    const auto fail = [&](impl::stream &st, relay_stream_code code, const std::string &why) {
      reply_id = st.id;
      reply.push_back(relay_stream_close(st.id, code, why));
      m.end(st, code, why, out);
    };
    switch (f.type) {
    case relay_stream_frame::kind::open: {
      if (s || f.stream_id.size() != kRelayStreamIdBytes)
        break; // a duplicate: the relay never forwards one
      std::size_t waiting = 0;
      for (const auto &[id, o] : m.streams)
        if (!o->opener && (o->now == impl::phase::verifying || o->now == impl::phase::meta ||
                           o->now == impl::phase::offered))
          ++waiting;
      std::string hello, why;
      auto n = std::make_shared<impl::stream>();
      parse_stream_meta(f.meta, n->meta, n->tag, &hello);
      relay_stream_code code = relay_stream_code::none;
      if (waiting >= kStreamOffersMax) {
        code = relay_stream_code::limit;
        why = std::to_string(kStreamOffersMax) + " streams are waiting to be taken here";
      } else if (m.signer && hello.empty()) {
        code = relay_stream_code::refused;
        why = "this host takes only end-to-end encrypted streams";
      } else if (!m.signer && !hello.empty()) {
        code = relay_stream_code::refused;
        why = "this host cannot open an end-to-end encrypted stream (no device key)";
      }
      if (code != relay_stream_code::none) {
        reply_id = f.stream_id;
        reply.push_back(relay_stream_close(f.stream_id, code, why));
        break;
      }
      n->id = f.stream_id;
      n->handle = stream_handle(n->id);
      n->peer = f.from_pid;
      n->max_chunk = f.max_chunk;
      m.streams[n->id] = n;
      if (!m.signer) {
        n->now = impl::phase::offered;
        m.offers.push_back(n->id);
        out.ids.push_back(std::string()); // the offer watchers
        out.ids.push_back(n->id);
        break;
      }
      // Encrypted: the opener's hello first, then room for its first message.
      n->now = impl::phase::verifying;
      n->x9 = x9_session::start(*m.signer, n->id, /*opener=*/false, m.pid, n->peer, n->tag);
      if (!n->x9) {
        fail(*n, relay_stream_code::error, "this host could not sign its end of the handshake");
        break;
      }
      n->peer_hello = std::move(hello);
      bool wait = false;
      reply_id = n->id;
      m.check_hello(*n, reply, wait, out);
      check = wait;
      break;
    }
    case relay_stream_frame::kind::credit: {
      if (!s || !s->opener || s->now == impl::phase::ended || f.credit == 0)
        break;
      s->granted += f.credit;
      if (s->x9 && !s->x9->ready()) {
        // The receiver's first credit carries its hello.
        if (s->now != impl::phase::opening || f.handshake.empty()) {
          fail(*s, relay_stream_code::error,
               "the receiver did not answer the end-to-end handshake");
          break;
        }
        s->now = impl::phase::verifying;
        s->peer_hello = std::move(f.handshake);
        bool wait = false;
        reply_id = s->id;
        m.check_hello(*s, reply, wait, out);
        check = wait;
        break;
      }
      // A plain stream's first credit accepts it; an encrypted one's, the one after its meta.
      if (s->now == impl::phase::opening && (!s->x9 || s->meta_sent)) {
        s->now = impl::phase::open;
        if (s->done) {
          outcome o;
          o.ok = true;
          o.handle = s->handle;
          out.answers.emplace_back(std::move(s->done), std::move(o));
          s->done = nullptr;
        }
      }
      out.ids.push_back(s->id);
      break;
    }
    case relay_stream_frame::kind::data: {
      if (!s || s->opener ||
          (s->now != impl::phase::open && !(s->x9 && s->now == impl::phase::meta)))
        break;
      const std::uint64_t n = f.bytes.size();
      if (f.seq != s->next_seq) {
        fail(*s, relay_stream_code::error, "data out of order");
        break;
      }
      if (s->received_wire + n > s->given) {
        fail(*s, relay_stream_code::flow, "data past the credit granted");
        break;
      }
      ++s->next_seq;
      s->received_wire += n;
      if (!s->x9) {
        s->received += n;
        s->waiting += n;
        if (n > 0)
          s->inbox.push_back({std::move(f.bytes), n});
        out.ids.push_back(s->id);
        break;
      }
      std::string plain;
      bool final = false;
      if (s->now == impl::phase::meta) {
        // The header, then the application's meta: then the program is offered the stream.
        if (n < kX9HeaderBytes ||
            !s->x9->take_header(std::string_view(f.bytes).substr(0, kX9HeaderBytes)) ||
            !s->x9->open(std::string_view(f.bytes).substr(kX9HeaderBytes), plain, final) || final) {
          fail(*s, relay_stream_code::error, "the stream's first message did not decrypt");
          break;
        }
        s->meta = std::move(plain);
        s->now = impl::phase::offered;
        m.offers.push_back(s->id);
        out.ids.push_back(std::string());
        out.ids.push_back(s->id);
        break;
      }
      if (s->final_in) {
        fail(*s, relay_stream_code::error, "data after the stream's last message");
        break;
      }
      if (!s->x9->open(f.bytes, plain, final)) {
        fail(*s, relay_stream_code::error,
             "a chunk did not decrypt: it was altered, dropped or reordered on the way");
        break;
      }
      s->final_in = final;
      s->received += plain.size();
      s->waiting += plain.size();
      if (!plain.empty())
        s->inbox.push_back({std::move(plain), n});
      else
        s->ungranted += n; // nothing to read, so nothing waits to grant it back
      out.ids.push_back(s->id);
      break;
    }
    case relay_stream_frame::kind::close: {
      if (!s || s->now == impl::phase::ended)
        break;
      // The relay refused an open (its roster may lag a join): once more, a little later.
      if (s->opener && s->now == impl::phase::opening && f.by_relay &&
          f.code == relay_stream_code::refused && s->retry && s->tries == 0 && !s->meta_sent &&
          !(s->x9 && s->x9->ready())) {
        s->tries = 1;
        retry = true;
        reply_id = s->id;
        break;
      }
      relay_stream_code code = f.code;
      std::string why = f.reason;
      if (code == relay_stream_code::none)
        code = relay_stream_code::error;
      // An encrypted stream is whole only when its last message came: a `done` without it was
      // cut short on the way.
      if (code == relay_stream_code::done && !s->opener && s->x9 && !s->final_in) {
        code = relay_stream_code::error;
        why = "the stream was cut short: it ended without its last message";
      }
      m.end(*s, code, why, out);
      break;
    }
    }
  }
  if (!reply.empty()) {
    std::lock_guard<std::mutex> sl(m.send_mu);
    if (reply.front().type == relay_stream_frame::kind::close)
      for (relay_stream_frame &r : reply)
        m.put(std::move(r)); // the stream has ended here either way
    else
      m.put_all(reply_id, std::move(reply), out);
  }
  if (retry) {
    std::weak_ptr<impl> w = _impl;
    m.after(kStreamRetryMs, [w, id = reply_id] {
      if (const auto i = w.lock())
        i->resend_open(id);
    });
  }
  if (check)
    m.schedule_check(reply_id);
  m.finish(out);
}

std::string room_stream_client::open(const std::string &to_pid, const std::string &meta,
                                     const open_options &opts, open_done done, std::string *error) {
  impl &m = *_impl;
  const auto refuse = [&](std::string why) {
    if (error)
      *error = std::move(why);
    return std::string();
  };
  const bool e2ee = this->e2ee();
  // Encrypted, the application's meta is the stream's first message, which the receiver gives
  // room for (kStreamMetaCredit); in the open, only the handshake and the tag.
  if (e2ee && meta.size() > kRelayStreamMetaMax)
    return refuse("the meta takes " + std::to_string(meta.size()) + " bytes, past 4096");
  std::string wire = stream_meta_wire(e2ee ? std::string() : meta, opts.tag,
                                      e2ee ? std::string(kX9HelloBytes, '\0') : std::string());
  if (wire.size() > kRelayStreamMetaMax)
    return refuse("the meta and tag take " + std::to_string(wire.size()) +
                  " bytes; a stream's open carries at most 4096");
  auto s = std::make_shared<impl::stream>();
  s->opener = true;
  s->peer = to_pid;
  s->tag = opts.tag;
  s->max_chunk = opts.max_chunk == 0 ? kStreamChunkDefault : opts.max_chunk;
  // Encrypted, the first frame is the header and the meta in one message, and a chunk needs room
  // for more than its overhead.
  if (e2ee && (s->max_chunk <= 2 * kX9ChunkOverhead ||
               s->max_chunk < kX9HeaderBytes + kX9ChunkOverhead + meta.size()))
    return refuse("max_chunk " + std::to_string(s->max_chunk) +
                  " is too small for this end-to-end encrypted stream: its first frame takes " +
                  std::to_string(kX9HeaderBytes + kX9ChunkOverhead + meta.size()));
  s->retry = opts.retry;
  s->done = std::move(done);
  impl::after_change out;
  {
    std::lock_guard<std::mutex> sl(m.send_mu);
    relay_stream_frame f;
    {
      std::lock_guard<std::mutex> lk(m.mu);
      do
        s->id = random_id();
      while (m.streams.count(s->id) > 0);
      s->handle = stream_handle(s->id);
      if (e2ee) {
        s->x9 = m.signer
                    ? x9_session::start(*m.signer, s->id, /*opener=*/true, m.pid, to_pid, opts.tag)
                    : nullptr;
        if (!s->x9)
          return refuse("this host could not sign its end of the handshake");
        s->app_meta = meta;
        wire = stream_meta_wire(std::string(), opts.tag, s->x9->hello());
      }
      s->meta_wire = std::move(wire);
      m.streams[s->id] = s;
      f = relay_stream_open(s->id, m.room, to_pid, s->meta_wire, s->max_chunk);
    }
    std::vector<relay_stream_frame> one;
    one.push_back(std::move(f));
    m.put_all(s->id, std::move(one), out);
  }
  const std::string handle = s->handle;
  m.finish(out);
  return handle;
}

bool room_stream_client::send(const std::string &h, std::string_view bytes, std::size_t &taken,
                              std::string &error) {
  impl &m = *_impl;
  taken = 0;
  const std::string id = id_of(h);
  impl::after_change out;
  {
    std::lock_guard<std::mutex> sl(m.send_mu);
    std::vector<relay_stream_frame> frames;
    {
      std::lock_guard<std::mutex> lk(m.mu);
      const auto s = m.find(id);
      if (!s || !s->opener) {
        error = s ? h + " is a stream this host receives" : "no stream " + h + " here";
        return false;
      }
      const std::uint64_t room = m.room_of(*s);
      const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(room, bytes.size()));
      // Plain, a chunk is max_chunk of the bytes; encrypted, one message that fits in it.
      const std::size_t per = s->x9 ? s->max_chunk - kX9ChunkOverhead : s->max_chunk;
      for (std::size_t at = 0; at < n; at += per) {
        const std::size_t len = std::min<std::size_t>(per, n - at);
        std::string chunk =
            s->x9 ? s->x9->seal(bytes.substr(at, len), false) : std::string(bytes.substr(at, len));
        s->sent_wire += chunk.size();
        frames.push_back(relay_stream_data(s->id, s->seq++, std::move(chunk)));
      }
      s->sent += n;
      taken = n;
    }
    m.put_all(id, std::move(frames), out);
  }
  m.finish(out);
  return true;
}

std::uint64_t room_stream_client::room_for(const std::string &h) const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  const auto s = _impl->find(id_of(h));
  return s && s->opener ? _impl->room_of(*s) : 0;
}

bool room_stream_client::take_offer(offer &out) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  for (auto it = _impl->offers.begin(); it != _impl->offers.end();) {
    const auto s = _impl->find(*it);
    if (!s || s->now != impl::phase::offered) {
      it = _impl->offers.erase(it); // the relay refused it meanwhile (no first credit in time)
      continue;
    }
    if (_impl->reserved.count(s->tag)) {
      ++it; // the host's: left for take_offer(out, tag)
      continue;
    }
    _impl->offers.erase(it);
    out.handle = s->handle;
    out.from_pid = s->peer;
    out.meta = s->meta;
    out.tag = s->tag;
    return true;
  }
  return false;
}

bool room_stream_client::take_offer(offer &out, std::string_view tag) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  for (auto it = _impl->offers.begin(); it != _impl->offers.end();) {
    const auto s = _impl->find(*it);
    if (!s || s->now != impl::phase::offered) {
      it = _impl->offers.erase(it);
      continue;
    }
    if (s->tag != tag) {
      ++it;
      continue;
    }
    _impl->offers.erase(it);
    out.handle = s->handle;
    out.from_pid = s->peer;
    out.meta = s->meta;
    out.tag = s->tag;
    return true;
  }
  return false;
}

void room_stream_client::reserve_tag(const std::string &tag) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->reserved.insert(tag);
}

bool room_stream_client::accept(const std::string &h, std::uint64_t window, std::string &error) {
  impl &m = *_impl;
  const std::string id = id_of(h);
  if (window == 0)
    window = kStreamWindowDefault;
  impl::after_change out;
  {
    std::lock_guard<std::mutex> sl(m.send_mu);
    std::vector<relay_stream_frame> frames;
    {
      std::lock_guard<std::mutex> lk(m.mu);
      const auto s = m.find(id);
      if (!s || s->opener) {
        error = s ? h + " is a stream this host opened" : "no stream " + h + " here";
        return false;
      }
      if (s->now != impl::phase::offered) {
        error = s->now == impl::phase::ended
                    ? h + " has ended (" + std::string(relay_stream_code_name(s->code)) + ")"
                    : h + " is accepted already";
        return false;
      }
      m.offers.erase(std::remove(m.offers.begin(), m.offers.end(), id), m.offers.end());
      if (s->x9) // room for chunks beside the 17 bytes the opener keeps for its last message
        window = std::max<std::uint64_t>(window, kStreamWindowMinE2ee);
      s->now = impl::phase::open;
      s->window = window;
      // Encrypted, the room left from the meta's credit counts toward the window (but a credit
      // goes either way: it is what tells the opener it was accepted).
      const std::uint64_t outstanding = s->given - s->received_wire;
      const std::uint64_t grant = window > outstanding ? window - outstanding : 1;
      s->given += grant;
      frames.push_back(relay_stream_credit(s->id, grant));
      out.ids.push_back(s->id);
    }
    m.put_all(id, std::move(frames), out);
  }
  m.finish(out);
  return true;
}

room_stream_client::read_result room_stream_client::read(const std::string &h, std::size_t max) {
  impl &m = *_impl;
  read_result r;
  const std::string id = id_of(h);
  impl::after_change out;
  {
    std::lock_guard<std::mutex> sl(m.send_mu);
    std::vector<relay_stream_frame> frames;
    {
      std::lock_guard<std::mutex> lk(m.mu);
      const auto s = m.find(id);
      if (!s || s->opener)
        return r;
      r.known = true;
      const std::size_t want = max == 0 ? static_cast<std::size_t>(s->waiting) : max;
      // What the reads free of the credit: plain, each byte; encrypted, a chunk's wire bytes once
      // the whole chunk has been read.
      std::uint64_t freed = 0;
      while (r.bytes.size() < want && !s->inbox.empty()) {
        impl::chunk &front = s->inbox.front();
        const std::size_t size = front.bytes.size();
        const std::size_t len = std::min(size - s->head, want - r.bytes.size());
        if (s->head == 0 && len == size && r.bytes.empty())
          r.bytes = std::move(front.bytes);
        else
          r.bytes.append(front.bytes, s->head, len);
        s->head += len;
        if (!s->x9)
          freed += len;
        if (s->head >= size) {
          if (s->x9)
            freed += front.wire;
          s->inbox.pop_front();
          s->head = 0;
        }
      }
      s->waiting -= r.bytes.size();
      if (const std::uint64_t g = m.regrant(*s, freed); g > 0)
        frames.push_back(relay_stream_credit(s->id, g));
      if (r.bytes.empty() && s->now == impl::phase::ended) {
        r.ended = true;
        r.first_end = !s->end_read;
        r.code = relay_stream_code_name(s->code);
        r.reason = s->reason;
        s->end_read = true;
      }
    }
    m.put_all(id, std::move(frames), out);
  }
  m.finish(out);
  return r;
}

bool room_stream_client::close(const std::string &h, const std::string &code,
                               const std::string &reason) {
  impl &m = *_impl;
  const std::string id = id_of(h);
  impl::after_change out;
  {
    std::lock_guard<std::mutex> sl(m.send_mu);
    relay_stream_frame f, final;
    bool has_final = false;
    {
      std::lock_guard<std::mutex> lk(m.mu);
      const auto s = m.find(id);
      if (!s)
        return false;
      if (s->now == impl::phase::ended) {
        s->end_read = true;
        return false;
      }
      relay_stream_code c = code_named(code);
      if (c == relay_stream_code::none)
        c = s->opener || s->now != impl::phase::offered ? relay_stream_code::done
                                                        : relay_stream_code::refused;
      m.offers.erase(std::remove(m.offers.begin(), m.offers.end(), id), m.offers.end());
      // An encrypted stream the opener ends `done` ends with its last message, which marks it
      // whole (send keeps credit for it).
      if (s->opener && s->x9 && c == relay_stream_code::done && s->now == impl::phase::open) {
        std::string last = s->x9->seal(std::string_view(), true);
        s->sent_wire += last.size();
        final = relay_stream_data(s->id, s->seq++, std::move(last));
        has_final = true;
      }
      f = relay_stream_close(s->id, c, reason);
      m.end(*s, c, reason.empty() ? std::string("closed here") : reason, out);
      s->end_read = true;
    }
    if (has_final)
      m.put(std::move(final));
    m.put(std::move(f)); // the stream has ended here whether or not it reaches the relay
  }
  m.finish(out);
  return true;
}

bool room_stream_client::status_of(const std::string &h, status &out) const {
  std::uint64_t unsent = 0;
  {
    std::lock_guard<std::mutex> sl(_impl->send_mu);
    if (_impl->queued)
      unsent = _impl->queued();
  }
  std::lock_guard<std::mutex> lk(_impl->mu);
  const auto s = _impl->find(id_of(h));
  if (!s)
    return false;
  out = status{};
  out.handle = s->handle;
  out.peer = s->peer;
  out.opener = s->opener;
  switch (s->now) {
  case impl::phase::opening:
  case impl::phase::verifying:
  case impl::phase::meta:
    out.state = "opening";
    break;
  case impl::phase::offered:
    out.state = "offered";
    break;
  case impl::phase::open:
    out.state = "open";
    break;
  case impl::phase::ended:
    out.state = "ended";
    break;
  }
  out.code = relay_stream_code_name(s->code);
  out.reason = s->reason;
  out.sent = s->sent;
  out.received = s->received;
  out.credit = s->opener ? _impl->room_of(*s) : s->given - s->received_wire;
  out.waiting = s->waiting;
  out.window = s->window;
  out.unsent = unsent;
  out.tag = s->tag;
  out.e2ee = s->x9 != nullptr;
  return true;
}

void room_stream_client::set_e2ee(std::shared_ptr<const cvc::state_device_signer> signer,
                                  key_lookup_fn lookup) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->signer = signer && relay_stream_e2ee_available() ? std::move(signer) : nullptr;
  _impl->lookup = std::move(lookup);
}

bool room_stream_client::e2ee() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->signer != nullptr;
}

void room_stream_client::set_waits(std::chrono::milliseconds key_wait,
                                   std::chrono::milliseconds offer_wait) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->key_wait = key_wait;
  _impl->offer_wait = offer_wait;
}

std::string room_stream_client::fingerprint(const std::string &h) const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  const auto s = _impl->find(id_of(h));
  if (!s || !s->x9 || !s->x9->ready())
    return std::string();
  return x9_fingerprint(s->x9->device_key(), s->x9->peer_key());
}

std::vector<room_stream_client::status> room_stream_client::statuses() const {
  std::vector<std::string> handles;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    for (const auto &[id, s] : _impl->streams)
      handles.push_back(s->handle);
  }
  std::sort(handles.begin(), handles.end());
  std::vector<status> out;
  for (const std::string &h : handles)
    if (status st; status_of(h, st))
      out.push_back(std::move(st));
  return out;
}

std::uint64_t room_stream_client::watch(const std::string &h, std::function<bool()> fn) {
  impl &m = *_impl;
  auto w = std::make_shared<impl::watcher>();
  w->fn = std::move(fn);
  std::uint64_t wid = 0;
  {
    std::lock_guard<std::mutex> lk(m.mu);
    wid = m.next_watch++;
    m.watchers[wid] = {h.empty() ? std::string() : id_of(h), w};
  }
  // Registered first, so a change made while it runs here is not missed.
  if (w->run()) {
    std::lock_guard<std::mutex> lk(m.mu);
    m.watchers.erase(wid);
    return 0;
  }
  return wid;
}

void room_stream_client::unwatch(std::uint64_t id) {
  if (id == 0)
    return;
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->watchers.erase(id);
}

std::uint64_t room_stream_client::after(std::chrono::milliseconds ms, std::function<void()> fn) {
  return _impl->after(static_cast<int>(std::min<std::chrono::milliseconds::rep>(
                          std::max<std::chrono::milliseconds::rep>(ms.count(), 0), 1000000000)),
                      std::move(fn));
}

void room_stream_client::cancel_timer(std::uint64_t id) { _impl->cancel(id); }

namespace {
// The client a host installed, by app, and each mounted application's by scope (as room-call's).
struct installed_streams {
  static constexpr const char *app_slot = "cvc.ariadne.room-stream.client";
  std::mutex mu;
  std::shared_ptr<room_stream_client> client;
  std::map<std::string, std::shared_ptr<room_stream_client>> scoped;
};

bool under_scope(const std::string &path, const std::string &scope) {
  if (path.size() < scope.size() || path.compare(0, scope.size(), scope) != 0)
    return false;
  return path.size() == scope.size() ||
         path.compare(scope.size(), std::strlen(cvc::state::SEPARATOR), cvc::state::SEPARATOR) == 0;
}
} // namespace

void room_stream_client::install(cvc::app &app, std::shared_ptr<room_stream_client> client) {
  installed_streams &s = app.slot<installed_streams>();
  std::lock_guard<std::mutex> lk(s.mu);
  s.client = std::move(client);
}

std::shared_ptr<room_stream_client> room_stream_client::for_app(cvc::app &app) {
  installed_streams &s = app.slot<installed_streams>();
  std::lock_guard<std::mutex> lk(s.mu);
  return s.client;
}

void room_stream_client::install_scope(cvc::app &app, const std::string &scope,
                                       std::shared_ptr<room_stream_client> client) {
  installed_streams &s = app.slot<installed_streams>();
  std::lock_guard<std::mutex> lk(s.mu);
  s.scoped[scope] = std::move(client);
}

void room_stream_client::uninstall_scope(cvc::app &app, const std::string &scope) {
  installed_streams &s = app.slot<installed_streams>();
  std::lock_guard<std::mutex> lk(s.mu);
  s.scoped.erase(scope);
}

std::shared_ptr<room_stream_client> room_stream_client::for_scope(cvc::app &app,
                                                                  const std::string &scope) {
  installed_streams &s = app.slot<installed_streams>();
  std::lock_guard<std::mutex> lk(s.mu);
  const std::pair<const std::string, std::shared_ptr<room_stream_client>> *best = nullptr;
  for (const auto &e : s.scoped)
    if (!e.first.empty() && under_scope(scope, e.first) &&
        (!best || e.first.size() > best->first.size()))
      best = &e;
  return best ? best->second : s.client;
}

// ── the DSL ────────────────────────────────────────────────────────────────────────────────────

namespace {

using client_ptr = std::shared_ptr<room_stream_client>;

[[noreturn]] void raise(const std::string &verb, const std::string &code,
                        const std::string &reason) {
  throw se::dsl_error("RuntimeError", verb + ": " + code + ": " + reason, "builtin",
                      {{"code", se::value_t(code)}, {"reason", se::value_t(reason)}});
}

client_ptr client_for(cvc::app &app, const std::string &prefix, const std::string &verb) {
  client_ptr c = room_stream_client::for_scope(app, prefix);
  if (!c)
    raise(verb, "unavailable",
          "this document's host has joined no relay (a relay: block, or the host's --relay)");
  return c;
}

std::string text_arg(std::span<const se::value_t> args, std::size_t i, const char *verb,
                     const char *what) {
  const std::string *s = i < args.size() ? std::get_if<std::string>(&args[i].v) : nullptr;
  if (!s)
    throw se::dsl_error("TypeError", std::string(verb) + ": " + what + " is a string");
  return *s;
}

std::string handle_arg(std::span<const se::value_t> args, const char *verb) {
  return text_arg(args, 0, verb, "the stream's handle (the first argument)");
}

// A non-negative integer argument (a float with no fraction is one too); DEF when absent or nil.
std::uint64_t count_arg(std::span<const se::value_t> args, std::size_t i, const char *verb,
                        const char *what, std::uint64_t def) {
  if (i >= args.size() || args[i].is_nil())
    return def;
  if (const std::int64_t *n = std::get_if<std::int64_t>(&args[i].v); n && *n >= 0)
    return static_cast<std::uint64_t>(*n);
  if (const double *d = std::get_if<double>(&args[i].v);
      d && *d >= 0 && *d < 1.8e19 && static_cast<double>(static_cast<std::uint64_t>(*d)) == *d)
    return static_cast<std::uint64_t>(*d);
  throw se::dsl_error("TypeError",
                      std::string(verb) + ": " + what + " is a whole number, 0 or more");
}

double seconds_arg(std::span<const se::value_t> args, std::size_t i, const char *verb) {
  if (i >= args.size() || args[i].is_nil())
    return 0.0;
  if (const std::int64_t *n = std::get_if<std::int64_t>(&args[i].v); n && *n >= 0)
    return static_cast<double>(*n);
  if (const double *d = std::get_if<double>(&args[i].v); d && *d >= 0)
    return *d;
  throw se::dsl_error("TypeError", std::string(verb) + ": SECONDS is a number, 0 or more");
}

// The bytes of DATA: bytes as they are, a string's UTF-8.
std::string bytes_arg(const se::value_t &v, const char *verb) {
  if (const se::bytes_value *b = std::get_if<se::bytes_value>(&v.v))
    return b->data;
  if (const std::string *s = std::get_if<std::string>(&v.v))
    return *s;
  throw se::dsl_error("TypeError", std::string(verb) + ": DATA is bytes or a string");
}

// A meta value from the wire: what the opener sent, or its bytes when it is not one CBOR item.
se::value_t meta_value(const std::string &meta) {
  if (meta.empty())
    return se::value_t();
  try {
    return se::decode_cbor(meta, kWire);
  } catch (const std::exception &) {
    return se::make_bytes(meta);
  }
}

se::value_t status_value(const room_stream_client::status &s) {
  const auto n = [](std::uint64_t v) { return se::value_t(static_cast<std::int64_t>(v)); };
  return se::make_dict({{"handle", se::value_t(s.handle)},
                        {"peer", se::value_t(s.peer)},
                        {"role", se::value_t(std::string(s.opener ? "opener" : "receiver"))},
                        {"state", se::value_t(s.state)},
                        {"code", se::value_t(s.code)},
                        {"reason", se::value_t(s.reason)},
                        {"sent", n(s.sent)},
                        {"received", n(s.received)},
                        {"credit", n(s.credit)},
                        {"waiting", n(s.waiting)},
                        {"window", n(s.window)},
                        {"unsent", n(s.unsent)},
                        {"tag", se::value_t(s.tag)},
                        {"e2ee", se::value_t(s.e2ee)}});
}

// The end of a stream as a read finds it: nil after `done`, else what it raises.
se::value_t end_value(const room_stream_client::read_result &r, const std::string &verb) {
  if (r.code == "done")
    return se::value_t();
  raise(verb, r.code, r.reason.empty() ? std::string("the stream ended") : r.reason);
}

// Settle C with what FN gives (its value, or what it throws), and tell HOST.
void settle_with(se::async_host &host, const std::shared_ptr<se::async_call> &c,
                 const std::function<se::value_t()> &fn) {
  if (!c || c->cancel_requested())
    return;
  bool settled = false;
  try {
    settled = c->settle(fn(), nullptr);
  } catch (...) {
    settled = c->settle(se::value_t(), std::current_exception());
  }
  if (settled)
    host.finish(c);
}

// A check of a stream: true once it has its answer (in OUT, or thrown).
using check_fn = std::function<bool(se::value_t &out)>;

// Work that parks until CHECK, run now and after each change to H, has its answer; after SECONDS
// (0: none) it answers ON_TIMEOUT instead.
se::async_work wait_work(cvc::app &app, se::async_host &host, std::string prefix, std::string verb,
                         std::string h, check_fn check, double seconds, se::value_t on_timeout) {
  se::async_work work;
  work.start = [&app, &host, prefix, verb, h, check, seconds,
                on_timeout](const std::shared_ptr<se::async_call> &c) {
    const client_ptr client = client_for(app, prefix, verb);
    std::weak_ptr<se::async_call> wc = c;
    std::weak_ptr<room_stream_client> wclient = client;
    // The deadline's timer: whichever of it and the answer comes first takes the other away.
    struct deadline_box {
      std::mutex mu;
      bool over = false;
      std::uint64_t timer = 0;
      std::uint64_t end() {
        std::lock_guard<std::mutex> lk(mu);
        over = true;
        return std::exchange(timer, 0);
      }
    };
    auto deadline = std::make_shared<deadline_box>();
    const std::uint64_t wid = client->watch(h, [&host, wc, wclient, deadline, check] {
      se::value_t v;
      std::exception_ptr error;
      try {
        if (!check(v))
          return false;
      } catch (...) {
        error = std::current_exception();
      }
      if (const client_ptr cl = wclient.lock())
        cl->cancel_timer(deadline->end());
      const std::shared_ptr<se::async_call> call = wc.lock();
      if (call && !call->cancel_requested() && call->settle(v, error))
        host.finish(call);
      return true;
    });
    if (wid == 0)
      return;
    c->on_cancel([wclient, wid, deadline] {
      if (const client_ptr cl = wclient.lock()) {
        cl->unwatch(wid);
        cl->cancel_timer(deadline->end());
      }
    });
    if (seconds <= 0)
      return;
    const std::uint64_t timer = client->after(
        std::chrono::milliseconds(timer_ms(seconds)), [&host, wc, wclient, wid, on_timeout] {
          if (const client_ptr cl = wclient.lock())
            cl->unwatch(wid);
          settle_with(host, wc.lock(), [&] { return on_timeout; });
        });
    std::lock_guard<std::mutex> lk(deadline->mu);
    if (deadline->over)
      client->cancel_timer(timer); // answered while the timer was being set
    else
      deadline->timer = timer;
  };
  work.kernel = [&app, prefix, verb, h, check, seconds,
                 on_timeout](se::async_call &call) -> se::value_t {
    const client_ptr client = client_for(app, prefix, verb);
    struct box {
      std::mutex mu;
      std::condition_variable cv;
      bool done = false;
      se::value_t value;
      std::exception_ptr error;
    };
    auto b = std::make_shared<box>();
    const std::uint64_t wid = client->watch(h, [b, check] {
      se::value_t v;
      std::exception_ptr error;
      try {
        if (!check(v))
          return false;
      } catch (...) {
        error = std::current_exception();
      }
      std::lock_guard<std::mutex> lk(b->mu);
      b->value = std::move(v);
      b->error = error;
      b->done = true;
      b->cv.notify_all();
      return true;
    });
    const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
    std::unique_lock<std::mutex> lk(b->mu);
    while (!b->done) {
      if (call.cancelled() || (seconds > 0 && std::chrono::steady_clock::now() >= until)) {
        lk.unlock();
        client->unwatch(wid);
        if (call.cancelled())
          throw se::dsl_error("RuntimeError", verb + ": cancelled");
        return on_timeout;
      }
      b->cv.wait_for(lk, std::chrono::milliseconds(50));
    }
    if (b->error)
      std::rethrow_exception(b->error);
    return b->value;
  };
  return work;
}

constexpr const char *kOpenVerb = "room-stream-open";

// room-stream-open's work: the handle once the receiver's first credit comes.
se::async_work open_work(cvc::app &app, se::async_host &host, std::string prefix, std::string to,
                         std::string meta, room_stream_client::open_options opts) {
  const auto answer = [](const room_stream_client::outcome &o) -> se::value_t {
    if (!o.ok)
      raise(kOpenVerb, o.code, o.reason);
    return se::value_t(o.handle);
  };
  se::async_work work;
  work.start = [&app, &host, prefix, to, meta, opts,
                answer](const std::shared_ptr<se::async_call> &c) {
    const client_ptr client = client_for(app, prefix, kOpenVerb);
    std::weak_ptr<se::async_call> wc = c;
    std::string error;
    const std::string h = client->open(
        to, meta, opts,
        [&host, wc, answer](const room_stream_client::outcome &o) {
          settle_with(host, wc.lock(), [&] { return answer(o); });
        },
        &error);
    if (h.empty())
      throw se::dsl_error("ValueError", std::string(kOpenVerb) + ": " + error);
    std::weak_ptr<room_stream_client> wclient = client;
    c->on_cancel([wclient, h] {
      if (const client_ptr cl = wclient.lock())
        cl->close(h, "refused", "the opener stopped waiting");
    });
  };
  work.kernel = [&app, prefix, to, meta, opts, answer](se::async_call &call) -> se::value_t {
    const client_ptr client = client_for(app, prefix, kOpenVerb);
    struct box {
      std::mutex mu;
      std::condition_variable cv;
      bool done = false;
      room_stream_client::outcome o;
    };
    auto b = std::make_shared<box>();
    std::string error;
    const std::string h = client->open(
        to, meta, opts,
        [b](const room_stream_client::outcome &o) {
          std::lock_guard<std::mutex> lk(b->mu);
          b->o = o;
          b->done = true;
          b->cv.notify_all();
        },
        &error);
    if (h.empty())
      throw se::dsl_error("ValueError", std::string(kOpenVerb) + ": " + error);
    // An unanswered open is refused after kStreamOfferWaitMs (by the relay, or for an encrypted
    // stream by the receiver, after up to two waits for a published key): a little past that.
    const auto until = std::chrono::steady_clock::now() +
                       std::chrono::milliseconds(kStreamOfferWaitMs + 2 * kStreamKeyWaitMs + 10000);
    std::unique_lock<std::mutex> lk(b->mu);
    while (!b->done) {
      if (call.cancelled() || std::chrono::steady_clock::now() >= until) {
        lk.unlock();
        client->close(h, "refused", "the opener stopped waiting");
        if (call.cancelled())
          throw se::dsl_error("RuntimeError", std::string(kOpenVerb) + ": cancelled");
        throw se::dsl_error("TimeoutError", std::string(kOpenVerb) + ": no answer from " + to);
      }
      b->cv.wait_for(lk, std::chrono::milliseconds(50));
    }
    return answer(b->o);
  };
  return work;
}

// room-stream-file-send's state: LENGTH bytes of FILE from OFFSET, sent as credit comes. Each
// slice read is at most kSlice, and at most the credit there is.
struct file_send : std::enable_shared_from_this<file_send> {
  static constexpr std::size_t kSlice = 1u << 20;
  static constexpr const char *verb = "room-stream-file-send";
  client_ptr client;
  std::string h;
  std::shared_ptr<FileSource> file;
  std::uint64_t pos = 0, left = 0, length = 0, sent = 0;
  std::string pending; // read and not yet taken

  // Send what credit takes of `pending`; false (with OUT the end) once the stream has ended.
  bool push() {
    while (!pending.empty()) {
      std::size_t taken = 0;
      std::string error;
      if (!client->send(h, pending, taken, error))
        raise(verb, "error", error);
      if (taken == 0)
        return ended() == nullptr;
      pending.erase(0, taken);
      sent += taken;
    }
    return true;
  }
  // The stream's end, or null while it is open.
  std::unique_ptr<room_stream_client::status> ended() const {
    room_stream_client::status st;
    if (!client->status_of(h, st))
      return std::make_unique<room_stream_client::status>(st);
    if (st.state != "ended")
      return nullptr;
    return std::make_unique<room_stream_client::status>(st);
  }
  [[noreturn]] void fail_ended() const {
    const auto st = ended();
    raise(verb, st && !st->code.empty() ? st->code : "gone",
          "the stream ended after " + std::to_string(sent) + " of " + std::to_string(length) +
              " bytes" + (st && !st->reason.empty() ? ": " + st->reason : std::string()));
  }
  std::size_t next_slice() const {
    const std::uint64_t room = std::max<std::uint64_t>(client->room_for(h), 1);
    return static_cast<std::size_t>(std::min<std::uint64_t>({left, room, kSlice}));
  }
  void took(std::string bytes, const std::string &error) {
    if (!error.empty())
      raise(verb, "error", error);
    if (bytes.empty())
      raise(verb, "error", "the file ends at " + std::to_string(pos) + ", before the range's end");
    const std::size_t n = std::min<std::uint64_t>(bytes.size(), left);
    bytes.resize(n);
    pos += n;
    left -= n;
    pending = std::move(bytes);
  }
};

// A browser's file, read from the page's event loop: each slice once credit allows, then the
// next, until the range is sent (CALL settles with its length) or the stream ends.
void file_send_step(se::async_host &host, std::weak_ptr<se::async_call> wc,
                    std::shared_ptr<file_send> fs) {
  const std::shared_ptr<se::async_call> c = wc.lock();
  if (!c || c->cancel_requested())
    return;
  try {
    if (!fs->push())
      fs->fail_ended();
    if (!fs->pending.empty() || (fs->left > 0 && fs->client->room_for(fs->h) == 0)) {
      if (fs->ended())
        fs->fail_ended();
      fs->client->watch(fs->h, [&host, wc, fs] {
        if (fs->client->room_for(fs->h) == 0 && !fs->ended())
          return false;
        file_send_step(host, wc, fs);
        return true;
      });
      return;
    }
    if (fs->left == 0) {
      settle_with(host, c, [&] { return se::value_t(static_cast<std::int64_t>(fs->sent)); });
      return;
    }
    if (fs->length > 0)
      c->post(se::value_t(static_cast<double>(fs->sent) / static_cast<double>(fs->length)));
    fs->file->read(fs->pos, fs->next_slice(),
                   [&host, wc, fs](std::string bytes, std::string error) {
                     const std::shared_ptr<se::async_call> call = wc.lock();
                     if (!call || call->cancel_requested())
                       return;
                     try {
                       fs->took(std::move(bytes), error);
                     } catch (...) {
                       if (call->settle(se::value_t(), std::current_exception()))
                         host.finish(call);
                       return;
                     }
                     file_send_step(host, wc, fs);
                   });
  } catch (...) {
    if (c->settle(se::value_t(), std::current_exception()))
      host.finish(c);
  }
}

se::async_work file_send_work(cvc::app &app, se::async_host &host, std::string prefix,
                              std::string h, std::string file_handle, std::uint64_t offset,
                              std::uint64_t length) {
  const auto make = [&app, prefix, h, file_handle, offset, length] {
    auto fs = std::make_shared<file_send>();
    fs->client = client_for(app, prefix, file_send::verb);
    fs->h = h;
    fs->file = picked_files(app).find(file_handle);
    if (!fs->file)
      throw se::dsl_error("ValueError", std::string(file_send::verb) + ": " + file_handle +
                                            " is not a file this host holds (file-pick)");
    if (offset > fs->file->size() || length > fs->file->size() - offset)
      throw se::dsl_error("ValueError", std::string(file_send::verb) + ": the range " +
                                            std::to_string(offset) + "+" + std::to_string(length) +
                                            " is past the file's end (" +
                                            std::to_string(fs->file->size()) + " bytes)");
    room_stream_client::status st;
    if (!fs->client->status_of(h, st) || !st.opener)
      throw se::dsl_error("ValueError", std::string(file_send::verb) + ": " + h +
                                            " is not a stream this host opened");
    fs->pos = offset;
    fs->left = fs->length = length;
    return fs;
  };
  // A browser's file is read from the page's event loop, and so is every file in a page: its one
  // thread cannot block on credit that its event loop delivers.
#ifdef __EMSCRIPTEN__
  const bool by_events = true;
#else
  const std::shared_ptr<FileSource> probe = picked_files(app).find(file_handle);
  const bool by_events = probe && probe->reads_async();
#endif
  se::async_work work;
  if (by_events) {
    work.start = [&host, make](const std::shared_ptr<se::async_call> &c) {
      file_send_step(host, c, make());
    };
    return work;
  }
  work.kernel = [make](se::async_call &call) -> se::value_t {
    const std::shared_ptr<file_send> fs = make();
    // Wait for credit (or the end), checking for a cancel now and then.
    const auto wait_room = [&] {
      struct box {
        std::mutex mu;
        std::condition_variable cv;
        bool ready = false;
      };
      auto b = std::make_shared<box>();
      const std::uint64_t wid = fs->client->watch(fs->h, [b, fs] {
        if (fs->client->room_for(fs->h) == 0 && !fs->ended())
          return false;
        std::lock_guard<std::mutex> lk(b->mu);
        b->ready = true;
        b->cv.notify_all();
        return true;
      });
      std::unique_lock<std::mutex> lk(b->mu);
      while (!b->ready) {
        if (call.cancelled()) {
          lk.unlock();
          fs->client->unwatch(wid);
          throw se::dsl_error("RuntimeError", std::string(file_send::verb) + ": cancelled");
        }
        b->cv.wait_for(lk, std::chrono::milliseconds(50));
      }
    };
    while (fs->left > 0 || !fs->pending.empty()) {
      if (!fs->push())
        fs->fail_ended();
      if (fs->pending.empty() && fs->left == 0)
        break;
      if (!fs->pending.empty()) {
        wait_room();
        continue;
      }
      if (fs->client->room_for(fs->h) == 0) {
        wait_room();
        if (fs->ended())
          fs->fail_ended();
        continue;
      }
      std::string bytes, error;
      fs->file->read(fs->pos, fs->next_slice(), [&](std::string b, std::string e) {
        bytes = std::move(b);
        error = std::move(e);
      });
      fs->took(std::move(bytes), error);
      if (fs->length > 0)
        call.post(se::value_t(static_cast<double>(fs->sent) / static_cast<double>(fs->length)));
    }
    return se::value_t(static_cast<std::int64_t>(fs->sent));
  };
  return work;
}

} // namespace

void register_room_stream_intrinsics(cvc::app &app) {
  app.exec_async_host();
  register_action_intrinsics(
      app, "cvc.ariadne.room-stream",
      [&app](std::shared_ptr<se::environment> env, se::intrinsics_context &ictx) {
        se::async_host &host = app.exec_async_host();
        const std::string prefix = ictx.root_path;
        se::async_options io;
        io.io = true; // the relay's and the peer's time, not the program's

        // (room-stream-open PID [META [OPTS]]) / room-stream-open-async
        se::register_async_fn(
            env, host, "room-stream-open",
            [&app, &host, prefix](std::span<const se::value_t> args) -> se::async_work {
              const char *verb = "room-stream-open";
              const std::string to = text_arg(args, 0, verb, "PID");
              if (to.empty())
                throw se::dsl_error("ValueError", std::string(verb) + ": PID is empty");
              std::string meta;
              if (args.size() > 1 && !args[1].is_nil()) {
                try {
                  meta = se::encode_cbor(args[1], kWire);
                } catch (const std::invalid_argument &e) {
                  throw se::dsl_error("TypeError", std::string(verb) + ": META: " + e.what());
                }
              }
              room_stream_client::open_options opts;
              if (args.size() > 2 && !args[2].is_nil()) {
                if (!std::get_if<se::dict_ptr>(&args[2].v))
                  throw se::dsl_error("TypeError", std::string(verb) + ": OPTS is a dict");
                for (const auto &[key, value] : **std::get_if<se::dict_ptr>(&args[2].v)) {
                  const se::value_t v = value;
                  if (key == "tag") {
                    const std::string *t = std::get_if<std::string>(&v.v);
                    if (!t && !v.is_nil())
                      throw se::dsl_error("TypeError", std::string(verb) + ": \"tag\" is a string");
                    opts.tag = t ? *t : std::string();
                  } else if (key == "max_chunk") {
                    const se::value_t one[] = {v};
                    const std::uint64_t n = count_arg(one, 0, verb, "\"max_chunk\"", 0);
                    if (n > (16u << 20))
                      throw se::dsl_error("ValueError",
                                          std::string(verb) + ": \"max_chunk\" is at most 16 MiB");
                    opts.max_chunk = static_cast<std::uint32_t>(n);
                  } else if (key == "retry") {
                    opts.retry = v.is_truthy();
                  } else {
                    throw se::dsl_error("ValueError", std::string(verb) + ": no option \"" + key +
                                                          "\" (tag, max_chunk, retry)");
                  }
                }
              }
              return open_work(app, host, prefix, to, std::move(meta), std::move(opts));
            },
            io);

        // (room-stream-send H DATA) -> bytes taken
        se::builtins::register_fn(
            env, "room-stream-send",
            [&app, prefix](std::span<const se::value_t> args) -> se::value_t {
              const char *verb = "room-stream-send";
              const std::string h = handle_arg(args, verb);
              if (args.size() != 2)
                throw se::dsl_error("TypeError", std::string(verb) + ": (room-stream-send H DATA)");
              const std::string data = bytes_arg(args[1], verb);
              std::size_t taken = 0;
              std::string error;
              if (!client_for(app, prefix, verb)->send(h, data, taken, error))
                raise(verb, "unknown", error);
              return se::value_t(static_cast<std::int64_t>(taken));
            });

        // (room-stream-writable H [SECONDS]) / room-stream-writable-async
        se::register_async_fn(
            env, host, "room-stream-writable",
            [&app, &host, prefix](std::span<const se::value_t> args) -> se::async_work {
              const char *verb = "room-stream-writable";
              const std::string h = handle_arg(args, verb);
              const double seconds = seconds_arg(args, 1, verb);
              const client_ptr client = client_for(app, prefix, verb);
              room_stream_client::status st;
              if (!client->status_of(h, st) || !st.opener)
                raise(verb, "unknown",
                      st.handle.empty() ? "no stream " + h + " here"
                                        : h + " is a stream this host receives");
              std::weak_ptr<room_stream_client> wclient = client;
              check_fn check = [wclient, h](se::value_t &out) {
                const client_ptr c = wclient.lock();
                room_stream_client::status s;
                if (!c || !c->status_of(h, s) || s.state == "ended") {
                  out = se::value_t(false);
                  return true;
                }
                if (c->room_for(h) == 0)
                  return false;
                out = se::value_t(true);
                return true;
              };
              return wait_work(app, host, prefix, verb, h, std::move(check), seconds,
                               se::value_t(false));
            },
            io);

        // (room-stream-close H [CODE [REASON]]) -> #t when it was open
        se::builtins::register_fn(
            env, "room-stream-close",
            [&app, prefix](std::span<const se::value_t> args) -> se::value_t {
              const char *verb = "room-stream-close";
              const std::string h = handle_arg(args, verb);
              std::string code, reason;
              if (args.size() > 1 && !args[1].is_nil()) {
                code = text_arg(args, 1, verb, "CODE");
                if (code_named(code) == relay_stream_code::none)
                  throw se::dsl_error("ValueError", std::string(verb) +
                                                        ": CODE is done, refused, flow, gone, "
                                                        "limit or error, not \"" +
                                                        code + "\"");
              }
              if (args.size() > 2 && !args[2].is_nil())
                reason = text_arg(args, 2, verb, "REASON");
              return se::value_t(client_for(app, prefix, verb)->close(h, code, reason));
            });

        // (on-room-stream F) -> (F H FROM-PID META), or nil when no offer waits
        se::builtins::register_fn(
            env, "on-room-stream", [&app, prefix](se::call_args a) -> se::value_t {
              const char *verb = "on-room-stream";
              const std::span<const se::value_t> args = a.span();
              if (args.size() != 1 || (!std::get_if<se::closure_ptr>(&args[0].v) &&
                                       !std::get_if<se::native_fn>(&args[0].v)))
                throw se::dsl_error("TypeError", std::string(verb) +
                                                     ": (on-room-stream (lambda (h from meta) "
                                                     "...)): one function");
              room_stream_client::offer o;
              if (!client_for(app, prefix, verb)->take_offer(o))
                return se::value_t();
              const se::value_t call[] = {se::value_t(o.handle), se::value_t(o.from_pid),
                                          meta_value(o.meta)};
              return se::call_function(a.context(), args[0], call, "on-room-stream");
            });

        // (room-stream-accept H [WINDOW]) -> #t
        se::builtins::register_fn(env, "room-stream-accept",
                                  [&app, prefix](std::span<const se::value_t> args) -> se::value_t {
                                    const char *verb = "room-stream-accept";
                                    const std::string h = handle_arg(args, verb);
                                    const std::uint64_t window =
                                        count_arg(args, 1, verb, "WINDOW", 0);
                                    std::string error;
                                    if (!client_for(app, prefix, verb)->accept(h, window, error))
                                      raise(verb, "unknown", error);
                                    return se::value_t(true);
                                  });

        // (room-stream-read H [MAX]) / room-stream-read-async
        se::register_async_fn(
            env, host, "room-stream-read",
            [&app, &host, prefix](std::span<const se::value_t> args) -> se::async_work {
              const char *verb = "room-stream-read";
              const std::string h = handle_arg(args, verb);
              const std::size_t max = static_cast<std::size_t>(count_arg(args, 1, verb, "MAX", 0));
              const client_ptr client = client_for(app, prefix, verb);
              std::weak_ptr<room_stream_client> wclient = client;
              check_fn check = [wclient, h, max](se::value_t &out) {
                const client_ptr c = wclient.lock();
                if (!c)
                  raise("room-stream-read", "gone", "the host left its relay");
                const room_stream_client::read_result r = c->read(h, max);
                if (!r.known)
                  raise("room-stream-read", "unknown", "no stream " + h + " received here");
                if (!r.bytes.empty()) {
                  out = se::make_bytes(r.bytes);
                  return true;
                }
                if (!r.ended)
                  return false;
                out = end_value(r, "room-stream-read");
                return true;
              };
              return wait_work(app, host, prefix, verb, h, std::move(check), 0.0, se::value_t());
            },
            io);

        // (on-room-stream-data H F) -> (F H BYTES), (F H nil) once at a done end, or nil
        se::builtins::register_fn(
            env, "on-room-stream-data", [&app, prefix](se::call_args a) -> se::value_t {
              const char *verb = "on-room-stream-data";
              const std::span<const se::value_t> args = a.span();
              const std::string h = handle_arg(args, verb);
              if (args.size() != 2 || (!std::get_if<se::closure_ptr>(&args[1].v) &&
                                       !std::get_if<se::native_fn>(&args[1].v)))
                throw se::dsl_error("TypeError", std::string(verb) +
                                                     ": (on-room-stream-data H (lambda (h data) "
                                                     "...))");
              const client_ptr client = client_for(app, prefix, verb);
              const room_stream_client::read_result r = client->read(h, 0);
              if (!r.known)
                raise(verb, "unknown", "no stream " + h + " received here");
              se::value_t data;
              if (!r.bytes.empty())
                data = se::make_bytes(r.bytes);
              else if (!r.ended)
                return se::value_t(); // nothing yet
              else if (r.code != "done")
                end_value(r, verb); // raises, each time: never taken for a whole stream
              else if (!r.first_end)
                return se::value_t(); // its end was told already
              const se::value_t call[] = {se::value_t(h), data};
              return se::call_function(a.context(), args[1], call, "on-room-stream-data");
            });

        // (room-stream-file-send H FILE OFFSET LENGTH) / room-stream-file-send-async
        se::register_async_fn(
            env, host, "room-stream-file-send",
            [&app, &host, prefix](std::span<const se::value_t> args) -> se::async_work {
              const char *verb = "room-stream-file-send";
              const std::string h = handle_arg(args, verb);
              if (args.size() != 4)
                throw se::dsl_error("TypeError", std::string(verb) +
                                                     ": (room-stream-file-send H FILE OFFSET "
                                                     "LENGTH)");
              const std::string file = text_arg(args, 1, verb, "FILE (a file-pick handle)");
              const std::uint64_t offset = count_arg(args, 2, verb, "OFFSET", 0);
              const std::uint64_t length = count_arg(args, 3, verb, "LENGTH", 0);
              return file_send_work(app, host, prefix, h, file, offset, length);
            },
            io);

        // (room-stream-status H) -> dict or nil; (room-stream-list) -> list of them
        se::builtins::register_fn(env, "room-stream-status",
                                  [&app, prefix](std::span<const se::value_t> args) -> se::value_t {
                                    const char *verb = "room-stream-status";
                                    const std::string h = handle_arg(args, verb);
                                    room_stream_client::status st;
                                    if (!client_for(app, prefix, verb)->status_of(h, st))
                                      return se::value_t();
                                    return status_value(st);
                                  });
        // (room-stream-fingerprint H) -> 40 hex digits in groups of 5, or nil for a plain stream
        se::builtins::register_fn(env, "room-stream-fingerprint",
                                  [&app, prefix](std::span<const se::value_t> args) -> se::value_t {
                                    const char *verb = "room-stream-fingerprint";
                                    const std::string h = handle_arg(args, verb);
                                    const std::string fp =
                                        client_for(app, prefix, verb)->fingerprint(h);
                                    return fp.empty() ? se::value_t() : se::value_t(fp);
                                  });
        se::builtins::register_fn(env, "room-stream-list",
                                  [&app, prefix](std::span<const se::value_t> args) -> se::value_t {
                                    (void)args;
                                    std::vector<se::value_t> out;
                                    for (const room_stream_client::status &st :
                                         client_for(app, prefix, "room-stream-list")->statuses())
                                      out.push_back(status_value(st));
                                    return se::make_list(std::move(out));
                                  });
      });
}

} // namespace conference
} // namespace ariadne
} // namespace cvc

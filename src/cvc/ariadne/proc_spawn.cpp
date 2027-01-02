// Ariadne — proc-spawn and proc-kill: OS programs whose stdin, stdout and stderr are channels a
// document uses while they run. See inc/cvc/ariadne/proc_host.h (the verbs) and
// docs/roadmap/ARIADNE_STDIO.md 5.10 (IO-9b).
//
// Who runs where. A program's Stream (cvc/core/process.h) moves its bytes on threads of its own,
// and its channels are the scheduler's, which only the scheduler's thread may touch. So a Stream's
// handler only posts a call (scheduler_base::post_call), and everything a Program does to a channel
// is done in such a call, or in the verb. Nothing here waits for a program: a document that closes
// stops its own, and the app waits for them as it goes (proc_call.h, Leaving).
//
// Every queue between the two is bounded (S5). An output is read against credit: at most `window`
// bytes, the channel's capacity or 64 KiB, are on their way from the pipe to the channel, and they
// are granted again only once the channel took them, so a full channel stops the reads, the pipe
// fills and the program blocks. Its stdin takes one message at a time, the next once that one went
// to the program, so a full pipe leaves the messages queued on the channel, which fills, and the
// document's sender parks.
//
// A tee (`{tee: [...]}`) is the program's own: each message goes to its first target and to every
// copy, and the program's next output is read once all of them are done with it. So a copy into a
// full `wait` channel paces the program, as the slowest reader paces Unix tee, and one into a full
// `drop` channel loses only its own copy.
//
// How it ends. Each output's channel closes once all the program wrote there is in it; then the
// exit message is sent and the `exit` channel closes; then the program is forgotten. Once nothing
// of it runs, what its pipes still hold, no more than a pipe's room, goes to its own channels
// whatever theirs (Program::rest), so its exit never waits for a reader. Its channels are forgotten
// as each is drained (scheduler_base::reserve_channels), and what nobody reads is kept within a
// bound for the whole document (ProcTable::left).
//
// A scope that ends (a quit, an unmount, a load of its text again) takes its programs with it at
// once: each is told to stop and forgotten (ProcTable::close), so nothing here points to a
// scheduler that may go, and its Stream is the app's to wait for.

#include "proc_call.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cvc/core/process.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/scheduler_base.h>
#include <cvc/state/state_exec/stdio_binding.h>
#include <cvc/state/state_exec/stdio_pump.h> // stdio_payload
#include <cvc/state/state_exec/stdio_spec.h>
#include <deque>
#include <limits>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace cvc {
namespace ariadne {

using namespace proc_detail;

namespace {

namespace se = cvc::state_exec;
namespace pr = cvc::process;

constexpr const char *kSlot = "cvc.ariadne.procs";
constexpr const char *kSpawn = "proc-spawn";

// The most that a pipe holds (Linux lets a program make its own this large, and no larger), and so
// the most a program leaves for an output of its own once it has ended.
constexpr std::size_t kPipeMost = 1024 * 1024;

// What a document's ended programs may leave unread in their own channels, all of them together:
// the oldest program's goes first, and the last one's stays whatever its size.
constexpr std::size_t kLeftPrograms = 256;
constexpr std::size_t kLeftBytes = 16 * 1024 * 1024;

// A program's own channels, by descriptor (3: its exit): how much each holds, and what a full one
// does. stdin and stdout wait. stderr drops, and counts what it dropped in (msg-stats): a document
// that waits for `exit` and never reads stderr would otherwise hang, its program blocked in a
// write and so never exiting.
se::channel_flow_policy own_policy(int fd, std::size_t capacity) {
  se::channel_flow_policy p;
  p.capacity = capacity;
  p.bytes = true;
  p.full = fd == 2 ? se::channel_full::drop : se::channel_full::wait;
  p.host_sends = fd != 0; // only its stdin is the document's to write
  return p;
}

// Where a program's calls reach its scheduler from another thread, until the document goes.
struct Port {
  std::mutex m;
  se::scheduler_base *sched = nullptr; // null: closed
  bool post(std::function<void(se::scheduler_base &)> fn) {
    std::lock_guard<std::mutex> lock(m);
    return sched && sched->post_call(std::move(fn));
  }
  void close() {
    std::lock_guard<std::mutex> lock(m);
    sched = nullptr;
  }
};

// How many bytes at the end of `s` begin a UTF-8 character whose other bytes are still to come (0
// to 3): a chunk may end anywhere.
std::size_t begun_character(const std::string &s) {
  const std::size_t n = s.size();
  for (std::size_t back = 1; back <= 3 && back <= n; ++back) {
    const auto c = static_cast<unsigned char>(s[n - back]);
    if ((c & 0xC0) == 0x80)
      continue; // a later byte of one
    const std::size_t size = c >= 0xC2 && c <= 0xDF   ? 2
                             : c >= 0xE0 && c <= 0xEF ? 3
                             : c >= 0xF0 && c <= 0xF4 ? 4
                                                      : 1;
    return size > back ? back : 0;
  }
  return 0;
}

// What the program's own threads keep of it, which outlives the rest: its log lines and its place
// among the document's live programs.
struct Life {
  ProcHostPtr h;
  ProcEvent event; // the start event, its pid set by began()
  std::atomic<std::size_t> out_bytes{0}, err_bytes{0};
  std::atomic<bool> over{false}; // nothing of it runs any more: its outputs may still be unread
  std::mutex m;
  std::condition_variable cv;
  bool logged = false; // the start was said, so the exit may be

  void began(long long pid, std::function<void()> stop) {
    {
      std::lock_guard<std::mutex> lock(h->m);
      h->spawned.emplace(event.n, std::move(stop));
      ++h->starts;
      if (event.unbounded)
        ++h->unbounded_starts;
    }
    event.pid = pid;
    emit(h, event);
    {
      std::lock_guard<std::mutex> lock(m);
      logged = true;
    }
    cv.notify_all();
  }
  // On the program's thread, once it has ended. began() runs as soon as its start has returned.
  void ended(const pr::StreamExit &x) {
    {
      std::unique_lock<std::mutex> lock(m);
      cv.wait(lock, [this] { return logged; });
    }
    ProcEvent e = event;
    e.kind = ProcEvent::Kind::exit;
    e.args.clear();
    e.code = x.code;
    e.signal = x.signal;
    e.ms = x.ms;
    e.out_bytes = out_bytes.load();
    e.err_bytes = err_bytes.load();
    emit(h, e);
    gone();
  }
  // It no longer counts as running.
  void gone() {
    {
      std::lock_guard<std::mutex> lock(h->m);
      h->spawned.erase(event.n);
    }
    leave(h, event.scope);
  }
};

// Where one of its streams goes.
struct End {
  enum class Kind { own, to, null } kind = Kind::own;
  std::string name; // own: as the document names it ("proc.3.stdout")
  std::string key;  // the scheduler key: own and to
  std::vector<std::string> copies; // the scheduler keys that get a copy of each message (a tee)
};

class ProcTable;

class Program : public std::enable_shared_from_this<Program> {
public:
  Program(ProcTable &table, std::shared_ptr<Life> life, std::array<End, 3> ends, End exit,
          std::string scope, std::size_t window, bool binary)
      : table_(&table), life_(std::move(life)), ends_(std::move(ends)), exit_end_(std::move(exit)),
        scope_(std::move(scope)), window_(window), binary_(binary) {
    for (int fd : {1, 2}) {
      const End &e = ends_[fd];
      if (e.kind != End::Kind::null)
        out(fd).ways.push_back({e.key});
      for (const std::string &c : e.copies)
        out(fd).ways.push_back({c});
      out(fd).ended = out(fd).closed = out(fd).ways.empty();
    }
    in_done_ = ends_[0].kind == End::Kind::null;
  }

  const std::string &scope() const { return scope_; }
  std::uint64_t n() const { return life_->event.n; }
  std::string handle() const { return "proc:" + std::to_string(n()); }
  std::shared_ptr<Leaving> leaving() const { return life_->h->leaving.lock(); }
  const End &end(int fd) const { return ends_[static_cast<std::size_t>(fd)]; }
  const End &exit_end() const { return exit_end_; }

  // The scheduler thread, in the verb: its channels are `sched`'s from here on.
  void attach(se::scheduler_base &sched) {
    sched_ = &sched;
    port_->sched = &sched;
  }

  // What its Stream tells it: on the Stream's threads.
  pr::StreamHandlers handlers();
  // The kernel's thread: its Stream, started. False when the document went meanwhile; the caller
  // then ends it.
  bool adopt(std::shared_ptr<pr::Stream> &stream) {
    {
      std::lock_guard<std::mutex> lock(m_);
      if (gone_)
        return false;
      stream_ = stream;
    }
    post([](Program &p) { p.begin(); });
    return true;
  }
  // Any thread: it did not start, or no one has its handle.
  void failed() {
    post([](Program &p) { p.forget(); });
  }
  void abandon() {
    post([](Program &p) { p.retire(); });
  }
  // Whether `key` is a channel it reads or writes.
  bool serves(const std::string &key) const {
    const auto is = [&](const End &e) {
      return (e.kind != End::Kind::null && e.key == key) ||
             std::find(e.copies.begin(), e.copies.end(), key) != e.copies.end();
    };
    return std::any_of(ends_.begin(), ends_.end(), is) || is(exit_end_);
  }

  // Any thread: proc-kill. Stop it, without waiting, and let what it wrote go where it was to go
  // without waiting for room there. False when it has ended.
  bool kill() {
    const std::shared_ptr<pr::Stream> s = stream();
    if (!s || s->ended())
      return false;
    const bool ran = !life_->over;
    s->stop();
    post([](Program &p) {
      p.killed_ = true;
      p.rest();
    });
    return ran;
  }
  // Any thread: only its Stream is told to stop.
  void stop() {
    if (const std::shared_ptr<pr::Stream> s = stream())
      s->stop();
  }

  // The scheduler's thread: its scope ended, or its caller did before it had the handle. Its
  // channels go, and it is stopped; it is forgotten once it has ended.
  void retire();
  // Its scope's end, after retire(): no call of it reaches the scheduler or the table any more, so
  // both may go. What is left of it is the Stream, whose destructor waits for its end.
  std::shared_ptr<pr::Stream> detach() {
    port_->close();
    if (se::scheduler_base *const sched = std::exchange(sched_, nullptr))
      try {
        sched->drop_handle(handle());
      } catch (...) { // no memory for the row that listed it: read again with the next
      }
    std::lock_guard<std::mutex> lock(m_);
    gone_ = true;
    return std::move(stream_);
  }

private:
  // One channel an output goes to: its target first, then its copies.
  struct Way {
    std::string key;
    std::uint64_t ticket = 0; // of the message that waits for room there, or 0
    bool cut = false;         // it has closed
    std::size_t past = 0;     // once the program is over: how much may still go past its room
  };
  struct Out {
    std::vector<Way> ways;
    std::string pending;     // read, and not sent yet: at most the window
    std::string tail;        // the start of a UTF-8 sequence whose rest is to come
    std::size_t waiting = 0; // how many of its ways the message under way waits at
    std::size_t credit = 0;  // what may be read once none does
    bool ended = false;      // the pipe has
    bool cut = false;        // nothing more goes anywhere: its first way has closed
    bool closed = false; // all of it was sent, and its own channel closed
  };
  Out &out(int fd) { return outs_[static_cast<std::size_t>(fd - 1)]; }

  std::shared_ptr<pr::Stream> stream() {
    std::lock_guard<std::mutex> lock(m_);
    return stream_;
  }
  // Run `fn` on the scheduler's thread, while this lives there. It must not throw past here: what
  // does (no memory) ends the program rather than the scheduler's drain.
  template <class F> void post(F fn) { post_to(*port_, weak_from_this(), std::move(fn)); }
  template <class F> static void post_to(Port &port, std::weak_ptr<Program> w, F fn) {
    port.post([w = std::move(w), fn = std::move(fn)](se::scheduler_base &) mutable {
      const std::shared_ptr<Program> p = w.lock();
      if (!p)
        return;
      try {
        fn(*p);
      } catch (...) {
        try {
          p->retire();
        } catch (...) {
          p->stop();
        }
      }
    });
  }

  void begin();
  void end_stream();
  void pump(int fd);
  bool send(int fd, std::string bytes, std::size_t credit);
  void settled(int fd, std::size_t way, bool taken);
  void go_on(int fd);
  void rest();
  void admit(Way &way, std::size_t bytes);
  void cut(int fd);
  void arm();
  void feed(const se::value_t &msg);
  void input_over();
  void finish();
  void forget();

  ProcTable *table_; // whose it is: outlives it there
  const std::shared_ptr<Life> life_;
  const std::array<End, 3> ends_;
  const End exit_end_;
  const std::string scope_;
  const std::size_t window_;
  const bool binary_;
  const std::shared_ptr<Port> port_ = std::make_shared<Port>();

  // The scheduler's thread alone.
  se::scheduler_base *sched_ = nullptr;
  std::array<Out, 2> outs_;
  bool begun_ = false, retired_ = false, in_done_ = false, in_busy_ = false;
  bool over_ = false;   // nothing of it runs any more (StreamHandlers::gone)
  bool killed_ = false; // proc-kill, or the host turned programs off
  std::uint64_t in_ticket_ = 0;
  std::optional<pr::StreamExit> exit_;

  std::mutex m_; // the two below
  std::shared_ptr<pr::Stream> stream_;
  bool gone_ = false;
};

// A document's programs, in its document_scope, so they go with it. The table is looked up from
// any thread (proc-kill in a child of another group, disable_proc); a Program's channels are
// touched on the document's scheduler thread alone.
class ProcTable {
public:
  ~ProcTable() {
    try {
      close(std::string(), /*nested=*/true);
    } catch (...) { // no memory: what is left of each goes with the app
    }
  }

  // The scheduler's thread: end `scope`'s programs, and with `nested` those of the scopes under it:
  // how many there were. Every one is told to stop, and none is waited for here: a document closes
  // on the thread that draws. The app waits for them as it goes, one grace for all of them
  // (Leaving). What the ended ones left unread goes too.
  std::size_t close(const std::string &scope, bool nested) {
    const std::vector<std::shared_ptr<Program>> all = under(scope, nested);
    for (const auto &p : all)
      try {
        p->retire();
      } catch (...) { // the scheduler's own trouble: its channels go with it
        p->stop();
      }
    for (const auto &p : all) {
      const std::shared_ptr<Leaving> leaving = p->leaving();
      std::shared_ptr<pr::Stream> s = p->detach();
      erase(p->n());
      if (s && leaving)
        leaving->add(std::move(s));
    }
    for (auto it = left_.begin(); it != left_.end();) {
      if (!covers(scope, nested, it->scope)) {
        ++it;
        continue;
      }
      release(*it);
      it = left_.erase(it);
    }
    return all.size();
  }

  // The scheduler's thread: a program of `scope` ended with messages unread in `keys`, its own
  // channels, which a late reader may still want. A document that reads none of them, as one that
  // waits for the programs' exit alone, starts programs for as long as it runs: so they are kept
  // within a bound, the oldest program's released first. A released channel has ended, for whoever
  // reads it.
  void left(const std::string &scope, std::vector<std::string> keys) {
    std::size_t bytes = 0;
    const auto unread = [&](const std::vector<std::string> &of) {
      std::size_t messages = 0, held = 0;
      for (const std::string &key : of) {
        const se::channel_stats s = home_->get_channel_stats(key);
        messages += s.queued;
        held += s.bytes;
      }
      bytes += held;
      return std::pair(messages, held);
    };
    for (auto it = left_.begin(); it != left_.end();) {
      const auto [messages, held] = unread(it->keys);
      it->bytes = held;
      it = messages == 0 ? left_.erase(it) : std::next(it); // read since
    }
    if (!keys.empty()) {
      const std::size_t held = unread(keys).second;
      left_.push_back({scope, std::move(keys), held});
    }
    while (left_.size() > 1 && (left_.size() > kLeftPrograms || bytes > kLeftBytes)) {
      bytes -= left_.front().bytes;
      release(left_.front());
      left_.pop_front();
    }
  }

  void add(std::shared_ptr<Program> p) {
    std::lock_guard<std::mutex> lock(m_);
    const std::uint64_t n = p->n();
    programs_.emplace(n, std::move(p));
  }
  void erase(std::uint64_t n) {
    std::shared_ptr<Program> last; // goes outside the lock
    std::lock_guard<std::mutex> lock(m_);
    if (const auto it = programs_.find(n); it != programs_.end()) {
      last = std::move(it->second);
      programs_.erase(it);
    }
  }
  std::shared_ptr<Program> find(const std::string &handle, const std::string &scope) {
    std::lock_guard<std::mutex> lock(m_);
    for (const auto &[n, p] : programs_)
      if (p->scope() == scope && p->handle() == handle)
        return p;
    return nullptr;
  }
  // The scheduler's thread: where its programs' channels are, `sched`'s, from now on.
  void live_on(se::scheduler_base &sched) { home_ = &sched; }
  // The names it keeps for its programs' channels (scheduler_base::reserve_channels), a scope each.
  void keep(const std::string &prefix) {
    std::lock_guard<std::mutex> lock(m_);
    if (std::find(prefixes_.begin(), prefixes_.end(), prefix) == prefixes_.end())
      prefixes_.push_back(prefix);
  }
  std::vector<std::string> prefixes() {
    std::lock_guard<std::mutex> lock(m_);
    return prefixes_;
  }
  // Those of `scope` and, with `nested`, of the scopes under it; every one for "".
  std::vector<std::shared_ptr<Program>> under(const std::string &scope, bool nested = true) {
    std::vector<std::shared_ptr<Program>> found;
    std::lock_guard<std::mutex> lock(m_);
    for (const auto &[n, p] : programs_)
      if (covers(scope, nested, p->scope()))
        found.push_back(p);
    return found;
  }

private:
  // What a program that has ended left unread in its own channels.
  struct Left {
    std::string scope;
    std::vector<std::string> keys;
    std::size_t bytes = 0;
  };

  static bool covers(const std::string &scope, bool nested, const std::string &s) {
    if (!nested)
      return s == scope;
    return scope.empty() || (s.compare(0, scope.size(), scope) == 0 &&
                             (s.size() == scope.size() || s[scope.size()] == '.'));
  }
  void release(const Left &l) {
    for (const std::string &key : l.keys)
      try {
        home_->release_channel(key);
      } catch (...) { // no memory for the router's count of it: it goes with the scheduler
      }
  }

  std::mutex m_;
  std::map<std::uint64_t, std::shared_ptr<Program>> programs_; // by N
  std::vector<std::string> prefixes_;
  // The scheduler's thread alone.
  se::scheduler_base *home_ = nullptr; // set before a program is added
  std::deque<Left> left_;              // the oldest first
};

ProcTable *table_of(se::document_scope *doc) { return doc ? doc->slot<ProcTable>(kSlot) : nullptr; }

pr::StreamHandlers Program::handlers() {
  pr::StreamHandlers on;
  // Each keeps what it needs, and no owner of the Program: its last owner must not be a thread of
  // its own Stream, which the Stream's destructor waits for.
  const std::weak_ptr<Program> w = weak_from_this();
  const std::shared_ptr<Port> port = port_;
  const std::shared_ptr<Life> life = life_;
  const auto to = [w, port](auto fn) { post_to(*port, w, std::move(fn)); };
  on.output = [to, life](int fd, std::string bytes) {
    (fd == 1 ? life->out_bytes : life->err_bytes) += bytes.size();
    to([fd, bytes = std::move(bytes)](Program &p) mutable {
      Out &o = p.out(fd);
      if (o.cut)
        return;
      o.pending += bytes;
      p.pump(fd);
    });
  };
  on.output_end = [to](int fd) {
    to([fd](Program &p) {
      p.out(fd).ended = true;
      p.pump(fd);
    });
  };
  on.input_written = [to](std::size_t) {
    to([](Program &p) {
      p.in_busy_ = false;
      p.arm();
    });
  };
  on.input_end = [to] { to([](Program &p) { p.input_over(); }); };
  on.gone = [to, life] {
    life->over = true;
    to([](Program &p) {
      p.over_ = true;
      p.rest();
    });
  };
  on.exit = [to, life](const pr::StreamExit &x) {
    life->ended(x);
    to([x](Program &p) {
      p.exit_ = x;
      p.finish();
    });
  };
  return on;
}

// Its Stream runs: read its outputs, and take its stdin's first message.
void Program::begin() {
  begun_ = true;
  if (retired_) { // its scope ended while it started
    end_stream();
    return;
  }
  const std::shared_ptr<pr::Stream> s = stream();
  for (int fd : {1, 2})
    if (s && !out(fd).ways.empty())
      s->grant(fd, window_);
  arm();
}

// Send what `fd` brought, as far as its channel takes it; once the pipe has ended and all of it is
// sent, close the program's own channel.
void Program::pump(int fd) {
  Out &o = out(fd);
  if (!sched_ || retired_ || o.closed)
    return;
  while (!o.cut && o.waiting == 0 && !o.pending.empty()) {
    const std::size_t took = o.pending.size();
    std::string bytes = std::move(o.pending);
    o.pending.clear();
    if (!binary_) {
      // A chunk may end inside a character: its first bytes wait for the rest (at most 3).
      bytes.insert(0, o.tail);
      o.tail.clear();
      const std::size_t whole = bytes.size() - begun_character(bytes);
      o.tail = bytes.substr(whole);
      bytes.resize(whole);
    }
    if (bytes.empty()) { // none of it can be sent yet, and the rest must be read
      if (const auto s = stream())
        s->grant(fd, took);
      continue;
    }
    if (!send(fd, std::move(bytes), took))
      return;
  }
  if (!o.ended || o.waiting != 0)
    return;
  if (!o.cut && !o.tail.empty() && !send(fd, std::exchange(o.tail, {}), 0))
    return; // the output ended inside a character
  o.closed = true;
  if (ends_[fd].kind == End::Kind::own)
    sched_->close_channel(ends_[fd].key, "done", "");
  finish();
}

// One message of `fd`'s, to each of its ways: whether it is over at once. `credit` bytes may be
// read for it again when every one of them is done with it.
bool Program::send(int fd, std::string bytes, std::size_t credit) {
  const End &to = ends_[fd];
  se::value_t payload = binary_ ? se::make_bytes(std::move(bytes)) : se::value_t(as_text(bytes));
  se::value_t msg = se::make_dict(
      {{"status", se::value_t(std::string("delivered"))},
       {"path", se::value_t(to.kind == End::Kind::own ? to.name : out(fd).ways.front().key)},
       {"scope", se::value_t(scope_)},
       {"content_type",
        se::value_t(std::string(binary_ ? "application/octet-stream" : "text/plain"))},
       {"payload", std::move(payload)}});
  using kind = se::host_send_result::kind;
  Out &o = out(fd);
  const bool first_is_target = to.kind != End::Kind::null;
  for (std::size_t i = 0; i < o.ways.size(); ++i) {
    Way &way = o.ways[i];
    if (way.cut)
      continue;
    // Told in the middle of a delivery: it may only post, or write down what to do.
    const auto done = [w = weak_from_this(), fd, i](bool taken) {
      if (const std::shared_ptr<Program> p = w.lock())
        p->settled(fd, i, taken);
    };
    const bool copy = i > 0 || !first_is_target;
    const se::host_send_result r =
        copy ? sched_->host_send_copy(way.key, se::detail::copy_envelope(msg), done)
             : sched_->host_send(way.key, msg, done);
    switch (r.what) {
    case kind::parked:
      way.ticket = r.ticket;
      ++o.waiting;
      admit(way, credit);
      break;
    case kind::closed:
      way.cut = true;
      if (copy)
        break; // a copy's end is its own
      cut(fd); // as `head` ends what feeds it
      return true;
    case kind::remote: // a channel of another group's ({to: "/name"}): its home's rule, no waiting
      sched_->deliver_to_receivers(way.key, msg);
      break;
    case kind::full: // `refuse`: refused, and counted there
    case kind::taken:
      break;
    }
  }
  if (o.waiting != 0) {
    o.credit = credit;
    return false;
  }
  if (const auto s = stream(); s && credit > 0)
    s->grant(fd, credit);
  return true;
}

// Nothing more of `fd` goes anywhere: its pipe closes.
void Program::cut(int fd) {
  Out &o = out(fd);
  o.cut = true;
  o.pending.clear();
  o.tail.clear();
  if (const auto s = stream())
    s->close_output(fd);
}

// The message that waited at `way` is over there.
void Program::settled(int fd, std::size_t i, bool taken) {
  Out &o = out(fd);
  Way &way = o.ways[i];
  way.ticket = 0;
  --o.waiting;
  if (!taken) {
    way.cut = true;
    if (i == 0 && ends_[fd].kind != End::Kind::null)
      cut(fd);
  }
  go_on(fd);
}

// Once every way is done with the message under way: read more, and send what came since.
void Program::go_on(int fd) {
  Out &o = out(fd);
  if (o.waiting != 0)
    return;
  const std::size_t credit = std::exchange(o.credit, 0);
  if (const std::shared_ptr<pr::Stream> s = stream(); s && !o.cut && credit > 0)
    s->grant(fd, credit);
  if (!o.pending.empty() || o.ended)
    post([fd](Program &p) { p.pump(fd); });
}

// Once nothing of it runs (nothing before that): what its pipes still hold is all there is. That
// goes to its channels whatever their room, so that they close and its exit follows, read or not:
//
// - to its own channels always: the document's bound on what ended programs leave holds it
//   (ProcTable::left). What something outside its group still writes there, past what a pipe
//   holds, waits for room again;
// - to a channel of the document's ({to:}, "inherit") only after a proc-kill. Until then that
//   channel's policy holds, and the rest waits there, the program keeping its place among the live.
//   And only while the channel is not far past its room already: else the rest is dropped, so a
//   document that stops one program after another never fills it.
void Program::rest() {
  if (!over_ || retired_ || !sched_)
    return;
  for (int fd : {1, 2}) {
    Out &o = out(fd);
    for (std::size_t i = 0; i < o.ways.size() && !o.closed; ++i) {
      Way &way = o.ways[i];
      const bool own = i == 0 && ends_[fd].kind == End::Kind::own;
      if (way.cut || !(own || killed_))
        continue;
      if (!own && way.past == 0) {
        const se::channel_stats s = sched_->get_channel_stats(way.key);
        if (s.policy.full == se::channel_full::wait &&
            (s.policy.bytes ? s.bytes > s.policy.capacity + window_
                            : s.queued > s.policy.capacity)) {
          way.cut = true; // the others still get the rest
          if (way.ticket != 0) {
            sched_->cancel_host_send(way.key, std::exchange(way.ticket, 0));
            --o.waiting;
            go_on(fd);
          }
          continue;
        }
      }
      way.past = killed_ ? std::numeric_limits<std::size_t>::max() : kPipeMost;
      if (way.ticket != 0)
        admit(way, o.credit);
    }
  }
}

// The message of `bytes` that waits at `way` goes now, if so much may still go past the room there:
// settled() is told before this returns.
void Program::admit(Way &way, std::size_t bytes) {
  bytes = std::max<std::size_t>(bytes, 1);
  if (way.past < bytes)
    return;
  way.past -= bytes;
  sched_->admit_host_send(way.key, way.ticket);
}

// Take its stdin's next message, when the one before has gone to it.
void Program::arm() {
  if (!sched_ || retired_ || !begun_ || in_done_ || in_busy_ || in_ticket_ != 0)
    return;
  using kind = se::host_receive_result::kind;
  se::host_receive_result r = sched_->host_receive(
      ends_[0].key, [w = weak_from_this()](const se::value_t *msg, const se::channel_end *end) {
        const std::shared_ptr<Program> p = w.lock();
        if (!p)
          return;
        p->in_ticket_ = 0;
        if (msg)
          p->feed(*msg);
        else if (end)
          p->post([](Program &q) { q.arm(); }); // which finds the end
      });
  switch (r.what) {
  case kind::waiting:
    in_ticket_ = r.ticket;
    return;
  case kind::message:
    feed(r.msg);
    return;
  case kind::closed: // (msg-close stdin): the program reads its end
  case kind::remote:
    in_done_ = true;
    if (const auto s = stream())
      s->close_input();
    return;
  }
}

// One message to the program, as its text or its bytes. It may run in the middle of a delivery.
void Program::feed(const se::value_t &msg) {
  const std::shared_ptr<pr::Stream> s = stream();
  if (s && s->write(se::stdio_payload(msg)) == pr::Stream::Write::taken) {
    in_busy_ = true;
    return;
  }
  post([](Program &p) { p.input_over(); });
}

// Nothing more reaches the program: a send to its own stdin channel is refused as closed now.
void Program::input_over() {
  in_done_ = true;
  in_busy_ = false;
  if (!sched_)
    return;
  const End &in = ends_[0];
  if (in_ticket_ != 0)
    sched_->cancel_host_receive(in.key, std::exchange(in_ticket_, 0));
  if (in.kind == End::Kind::own && !retired_)
    sched_->close_channel(in.key, "done", "");
}

// Once it has ended, and its outputs are all sent: say so, and forget it.
void Program::finish() {
  if (!exit_ || !sched_)
    return;
  if (!retired_) {
    if (!out(1).closed || !out(2).closed)
      return;
    input_over();
    const pr::StreamExit &x = *exit_;
    const auto text = [](const std::string &s) {
      return s.empty() ? se::value_t() : se::value_t(s);
    };
    sched_->host_send(exit_end_.key,
                      se::make_dict({{"code", x.signal.empty() && x.error.empty()
                                                  ? se::value_t(static_cast<int64_t>(x.code))
                                                  : se::value_t()},
                                     {"signal", text(x.signal)},
                                     {"ms", se::value_t(static_cast<int64_t>(std::llround(x.ms)))},
                                     {"stopped", se::value_t(x.stopped)}}),
                      nullptr);
    sched_->close_channel(exit_end_.key, "done", "");
    std::vector<std::string> unread;
    for (const End *e : {&ends_[0], &ends_[1], &ends_[2], &exit_end_})
      if (e->kind == End::Kind::own && sched_->pending_message_count(e->key) > 0)
        unread.push_back(e->key);
    table_->left(scope_, std::move(unread));
  }
  forget();
}

// It is over, or never was: nothing of it is left but what its channels still hold.
void Program::forget() {
  if (!sched_)
    return;
  sched_->drop_handle(handle());
  if (!exit_) // it did not start: its channels never were
    for (const End *e : {&ends_[0], &ends_[1], &ends_[2], &exit_end_})
      if (e->kind == End::Kind::own) {
        sched_->close_channel(e->key, "done", "");
        sched_->release_channel(e->key);
      }
  sched_ = nullptr;
  table_->erase(n());
}

void Program::retire() {
  if (retired_)
    return;
  retired_ = true;
  if (sched_) {
    for (int fd : {1, 2})
      for (Way &way : out(fd).ways)
        if (way.ticket != 0) {
          sched_->cancel_host_send(way.key, std::exchange(way.ticket, 0));
          --out(fd).waiting;
        }
    if (in_ticket_ != 0)
      sched_->cancel_host_receive(ends_[0].key, std::exchange(in_ticket_, 0));
    for (const End *e : {&ends_[0], &ends_[1], &ends_[2], &exit_end_})
      if (e->kind == End::Kind::own) {
        sched_->close_channel(e->key, "gone", "its program's scope ended");
        sched_->release_channel(e->key); // what it held, nobody is left to read
      }
  }
  end_stream();
  finish(); // it may have ended already
}

// Stop it without waiting, its outputs unread.
void Program::end_stream() {
  if (const std::shared_ptr<pr::Stream> s = stream()) {
    s->close_output(1);
    s->close_output(2);
    s->stop();
  }
}

// ── the verbs ──────────────────────────────────────────────────────────────────────────────────

const std::string *string_of(const se::value_t &v) { return std::get_if<std::string>(&v.v); }

struct SpawnOpts {
  SharedOpts shared;
  se::value_t stdio; // a dict, or nil
};

SpawnOpts spawn_opts(const se::value_t &v) {
  SpawnOpts o;
  if (v.is_nil())
    return o;
  const auto *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    raise(kSpawn, "TypeError", "OPTS is a dict (stdio, env, cwd, binary), not " + v.type_name());
  for (const auto &[key, value] : **d) {
    if (key == "stdio") {
      if (!value.is_nil() && !std::holds_alternative<se::dict_ptr>(value.v))
        raise(kSpawn, "TypeError",
              "stdio is a dict (stdin, stdout, stderr), not " + value.type_name());
      o.stdio = value;
    } else if (!shared_opt(kSpawn, key, value, o.shared)) {
      raise(kSpawn, "ValueError",
            "'" + key + "' is not an option (stdio, env, cwd, binary)" +
                (key == "stdin"     ? ": send to its stdin channel"
                 : key == "timeout" ? ": stop it with proc-kill"
                                    : ""));
    }
  }
  return o;
}

// One place `n` of the program goes.
End target_end(se::intrinsics_context *ctx, se::stdio_name n, const se::stdio_target &asked) {
  using value = se::stdio_target::kind;
  End end;
  const std::string name = se::to_string(n);
  if (asked.k == value::own)
    return end;
  if (asked.k == value::null) {
    end.kind = End::Kind::null;
    return end;
  }
  const se::stdio_ptr caller = se::running_stdio(ctx);
  se::stdio_slot slot;
  se::stdio_ptr given; // the binding `to` names its channel with
  if (asked.k == value::inherit) {
    if (caller)
      slot = (*caller)[n];
    if (slot.k == se::stdio_slot::kind::host) {
      // Nothing of this process's is bound: its stdin is at its end, as read-line has it.
      if (n != se::stdio_name::in)
        raise(kSpawn, "RuntimeError",
              name + ": \"inherit\" needs a caller whose " + name +
                  " is a channel, and this host binds none");
      end.kind = End::Kind::null;
      return end;
    }
  } else {
    // A channel the caller could send on (receive on, for stdin), checked as spawn-opts checks it.
    given = se::parse_spawn_stdio(ctx, se::make_dict({{name, se::value_t(asked.channel)}}), caller,
                                  kSpawn);
    if (given)
      slot = (*given)[n];
    if (slot.k == se::stdio_slot::kind::host)
      raise(kSpawn, "ValueError", name + ": '" + asked.channel + "' is no channel here");
  }
  if (slot.k == se::stdio_slot::kind::null) {
    end.kind = End::Kind::null;
    return end;
  }
  // Its channel's first use, as a print's, a read-line's or a msg-send's: the policy the host (for
  // the caller's own stdin, stdout and stderr) or the document declares for it.
  bool callers = false;
  for (const se::stdio_name m : {se::stdio_name::in, se::stdio_name::out, se::stdio_name::err})
    if (caller && !callers && (*caller)[m] == slot) {
      se::use_stdio(ctx, *caller, m);
      callers = true;
    }
  if (!callers && given)
    se::use_stdio(ctx, *given, n);
  // As msg-send refuses it, and a print: another program's output is the host's to write. A program
  // may read one as its stdin.
  if (n != se::stdio_name::in && ctx->sched && ctx->sched->channel_host_sends(slot.key))
    raise(kSpawn, "PermissionError",
          name + ": '" + (asked.k == value::inherit ? slot.key : asked.channel) +
              "' is written by the host alone (an OS program's output): a document only receives "
              "on it");
  end.kind = End::Kind::to;
  end.key = slot.key;
  return end;
}

// One name of `stdio`: where that stream of the program goes, and its copies.
End spawn_end(se::intrinsics_context *ctx, se::stdio_name n, const se::value_t &v) {
  if (v.is_nil())
    return End(); // not given: its own
  se::stdio_spec spec;
  std::string why;
  if (!se::parse_stdio_spec(n, v, spec, why))
    raise(kSpawn,
          string_of(v) || std::holds_alternative<se::dict_ptr>(v.v) ? "ValueError" : "TypeError",
          why);
  End end = target_end(ctx, n, spec.primary);
  for (const se::stdio_target &c : spec.copies) {
    const End copy = target_end(ctx, n, c);
    if (copy.kind == End::Kind::null)
      continue; // the caller's own goes nowhere
    // Two names may be one channel ("inherit", and the channel it is).
    if ((end.kind == End::Kind::to && end.key == copy.key) ||
        std::find(end.copies.begin(), end.copies.end(), copy.key) != end.copies.end())
      raise(kSpawn, "ValueError",
            std::string(se::to_string(n)) + "'s tee names the channel '" + copy.key + "' twice");
    end.copies.push_back(copy.key);
  }
  return end;
}

se::async_work proc_spawn_work(const ProcHostPtr &h, se::intrinsics_context *ctx,
                               const std::shared_ptr<const ProcGrant> &grant,
                               std::span<const se::value_t> args) {
  if (!h->on->load())
    raise(kSpawn, "RuntimeError", "the host has turned programs off");
  if (args.empty() || args.size() > 3)
    raise(kSpawn, "TypeError", "expected (proc-spawn PROGRAM [ARGS] [OPTS])");
  const SpawnOpts opts = spawn_opts(args.size() > 2 ? args[2] : se::value_t());
  const std::string scope = ctx->root_path;
  CheckedCall c = check_call(h, kSpawn, scope, grant, args[0],
                             args.size() > 1 ? args[1] : se::value_t(), opts.shared);

  // Who owns it, and where its channels live: this document's, in the group that is the home of its
  // keys. A child in another group (spawn-isolated, an action group) has one or neither.
  ProcTable *const table = table_of(ctx->document);
  if (!ctx->sched || !table)
    raise(kSpawn, "RuntimeError", "no document here to own the program");
  se::scheduler_base &sched = ctx->sched->resolved();
  const std::string prefix = se::resolve_channel_key(scope, "proc.");
  if (!sched.reserve_channels(prefix))
    raise(kSpawn, "RuntimeError",
          "this process runs outside its document's own group, where a program's channels live");
  table->live_on(sched);
  table->keep(prefix);

  std::array<End, 3> ends;
  if (const auto *d = std::get_if<se::dict_ptr>(&opts.stdio.v); d && *d)
    for (const auto &[key, value] : **d) {
      se::stdio_name n;
      if (!se::parse_stdio_name(key, n))
        raise(kSpawn, "ValueError", "stdio: '" + key + "' is not one of stdin, stdout and stderr");
      ends[static_cast<std::size_t>(n)] = spawn_end(ctx, n, value);
    }
  if (ends[0].kind == End::Kind::to && sched.get_channel_stats(ends[0].key).remote)
    raise(kSpawn, "RuntimeError",
          "stdin: '" + ends[0].key + "' is another group's channel, which a program can't read");

  enter(h, c.who); // counted from here on
  auto life = std::make_shared<Life>();
  life->h = h;
  life->event = start_event(c);
  {
    std::lock_guard<std::mutex> lock(h->m);
    life->event.n = ++h->next_n;
  }
  // Until it runs: whatever keeps it from that (a refusal below, a start that fails, a call whose
  // caller is killed before its turn came) gives back its place and its channels.
  struct Launch {
    std::shared_ptr<Life> life;
    std::shared_ptr<Program> program;
    bool over = false;
    void fail() {
      if (std::exchange(over, true))
        return;
      life->gone();
      if (program)
        program->failed();
    }
    ~Launch() { fail(); }
  };
  const auto launch = std::make_shared<Launch>();
  launch->life = life;

  // Its own channels. A name of theirs is made once: N is never given again in this app.
  const std::string base = "proc." + std::to_string(life->event.n) + ".";
  End exit;
  const std::size_t capacity = h->limits.channel_capacity;
  const auto own = [&](End &e, int fd, const char *what) {
    e.name = base + what;
    e.key = se::resolve_channel_key(scope, e.name);
  };
  own(exit, 3, "exit");
  for (int fd : {0, 1, 2})
    if (ends[fd].kind == End::Kind::own)
      own(ends[fd], fd, se::to_string(static_cast<se::stdio_name>(fd)));
  auto program = std::make_shared<Program>(
      *table, life, ends, exit, scope, std::min(capacity, pr::kStreamChunk), opts.shared.binary);
  program->attach(sched);
  launch->program = program;
  table->add(program);
  se::host_handle held{program->handle(), sched.current_pid(), {}};
  for (int fd : {0, 1, 2, 3}) {
    const End &e = fd == 3 ? program->exit_end() : program->end(fd);
    held.keys.insert(held.keys.end(), e.copies.begin(), e.copies.end());
    if (e.kind == End::Kind::null)
      continue;
    held.keys.push_back(e.key);
    if (e.kind == End::Kind::own && !sched.declare_channel(e.key, own_policy(fd, capacity)))
      raise(kSpawn, "RuntimeError",
            "the channel '" + e.name + "' is declared already (proc.* names are the host's)");
  }
  sched.hold_handle(std::move(held));

  pr::StreamRequest req;
  req.program = c.path;
  req.args = c.args;
  req.env = c.env;
  req.cwd = c.cwd;
  const auto mode = [&](int fd) {
    const End &e = program->end(fd);
    return e.kind == End::Kind::null && e.copies.empty() ? pr::StdioMode::null
                                                         : pr::StdioMode::pipe;
  };
  req.in = mode(0);
  req.out = mode(1);
  req.err = mode(2);
  req.chunk = std::min(capacity, pr::kStreamChunk);
  req.kill_grace = h->limits.kill_grace;

  const auto name_of = [&](const End &e) {
    return e.kind == End::Kind::own ? se::value_t(e.name) : se::value_t();
  };
  se::value_t reply = se::make_dict({{"handle", se::value_t(program->handle())},
                                     {"stdin", name_of(program->end(0))},
                                     {"stdout", name_of(program->end(1))},
                                     {"stderr", name_of(program->end(2))},
                                     {"exit", se::value_t(program->exit_end().name)}});
  se::async_work work;
  work.kernel = [launch, what = c.who.program, req = std::move(req),
                 reply = std::move(reply)](se::async_call &call) -> se::value_t {
    const std::shared_ptr<Program> program = launch->program;
    const std::shared_ptr<Life> life = launch->life;
    std::string error;
    std::shared_ptr<pr::Stream> stream;
    if (call.cancel_requested())
      error = "its caller was stopped";
    else
      stream = pr::Stream::start(req, program->handlers(), error);
    if (!stream) {
      launch->fail();
      raise(kSpawn, "RuntimeError", what + " did not start: " + error);
    }
    launch->over = true;
    const bool wanted = program->adopt(stream);
    life->began(stream->pid(), [w = std::weak_ptr<Program>(program)] {
      if (const std::shared_ptr<Program> p = w.lock())
        p->kill();
    });
    if (!wanted || !life->h->on->load()) // its scope went, or the host turned programs off
      stream->stop();
    if (!wanted) // waited for with the others of a scope that went, not here
      if (const std::shared_ptr<Leaving> leaving = program->leaving())
        leaving->add(std::move(stream));
    if (wanted && call.cancel_requested())
      program->abandon();
    return reply;
  };
  return work;
}

} // namespace

void bind_spawn_verbs(const ProcHostPtr &h, const se::environment_ptr &env,
                      se::intrinsics_context *ictx, const std::shared_ptr<const ProcGrant> &grant) {
  se::async_options io; // its start alone, which the operating system may take its time over
  io.io = true;
  se::register_async_fn(
      env, ictx, kSpawn,
      [h, ictx, grant](std::span<const se::value_t> args) -> se::async_work {
        return proc_spawn_work(h, ictx, grant, args);
      },
      io);
  se::builtins::register_fn(
      env, "proc-kill", [ictx](std::span<const se::value_t> a) -> se::value_t {
        const std::string *handle = a.size() == 1 ? string_of(a[0]) : nullptr;
        if (!handle)
          raise("proc-kill", "TypeError", "expected (proc-kill HANDLE), proc-spawn's \"proc:N\"");
        ProcTable *const t = table_of(ictx->document);
        const std::shared_ptr<Program> p = t ? t->find(*handle, ictx->root_path) : nullptr;
        return se::value_t(p && p->kill());
      });
}

std::vector<std::string> scope_programs(se::document_scope *doc, const std::string &scope) {
  std::vector<std::string> handles;
  if (ProcTable *const t = table_of(doc))
    for (const std::shared_ptr<Program> &p : t->under(scope))
      handles.push_back(p->handle());
  return handles;
}

std::vector<std::string> program_scopes(se::document_scope *doc) {
  std::vector<std::string> scopes;
  if (ProcTable *const t = table_of(doc))
    for (const std::shared_ptr<Program> &p : t->under(std::string()))
      if (std::find(scopes.begin(), scopes.end(), p->scope()) == scopes.end())
        scopes.push_back(p->scope());
  return scopes;
}

bool program_uses(se::document_scope *doc, const std::string &key) {
  ProcTable *const t = table_of(doc);
  if (!t)
    return false;
  for (const std::shared_ptr<Program> &p : t->under(std::string()))
    if (p->serves(key))
      return true;
  return false;
}

void keep_program_channels(se::document_scope *doc, se::scheduler_base &sched) {
  if (ProcTable *const t = table_of(doc)) {
    t->live_on(sched);
    for (const std::string &prefix : t->prefixes())
      sched.reserve_channels(prefix);
  }
}

std::size_t close_scope_programs(se::document_scope *doc, const std::string &scope, bool nested) {
  ProcTable *const t = table_of(doc);
  return t ? t->close(scope, nested) : 0;
}

} // namespace ariadne
} // namespace cvc

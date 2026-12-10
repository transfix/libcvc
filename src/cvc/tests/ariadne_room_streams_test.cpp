// Relay byte streams in a client (cvc/ariadne/conference/room_streams.h; RELAY_STREAMS.md §1.7,
// X8b): two hosts' stream clients joined through a relay's own stream table (relay_streams.h) by
// in-process links, each drained by a writer thread as a transport's connection is, and the
// room-stream-* verbs in two documents.

#include <atomic>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/conference/room_streams.h>
#include <cvc/ariadne/files.h>
#include <cvc/core/app.h>
#include <cvc/state/relay_streams.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <functional>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

namespace conf = cvc::ariadne::conference;
using conf::room_stream_client;
using cvc::relay_stream_code;
using cvc::relay_stream_frame;

bool wait_until(const std::function<bool()> &pred, int ms = 10000) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
  while (!pred()) {
    if (std::chrono::steady_clock::now() >= until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

// The frames the relay's table queues for one end, handed to that end's client by the link's own
// writer thread, as a transport's connection writer writes them.
class pipe_link : public cvc::relay_stream_link {
public:
  using deliver_fn = std::function<void(relay_stream_frame &&)>;
  explicit pipe_link(deliver_fn d) : _deliver(std::move(d)) {}
  ~pipe_link() override { stop(); }
  void stop() {
    close();
    std::thread t;
    {
      std::lock_guard<std::mutex> lk(_mu);
      _stopped = true;
      t.swap(_writer);
    }
    if (t.joinable())
      t.join();
  }

protected:
  void ensure_writer() override {
    std::lock_guard<std::mutex> lk(_mu);
    if (_started || _stopped)
      return;
    _started = true;
    _writer = std::thread([this] {
      item it;
      while (pop(it)) {
        relay_stream_frame f = std::move(it.frame);
        done(it);
        it = item();
        _deliver(std::move(f));
      }
    });
  }

private:
  deliver_fn _deliver;
  std::mutex _mu;
  bool _started = false, _stopped = false;
  std::thread _writer;
};

// A relay's stream table, with arisrv's admit (both ends joined in the room) over `joined`.
struct test_relay {
  explicit test_relay(cvc::relay_stream_limits limits = cvc::relay_stream_limits())
      : table(limits) {
    table.set_admit([this](const cvc::relay_stream_request &r, std::string &why) {
      std::lock_guard<std::mutex> lk(mu);
      if (r.room != "room") {
        why = "this relay's room is room";
        return relay_stream_code::refused;
      }
      if (!joined.count(r.from_pid) || !joined.count(r.to_pid)) {
        why = "both ends must be joined in the room";
        return relay_stream_code::refused;
      }
      return relay_stream_code::none;
    });
    table.add_finder(this, [this](const std::string &pid) -> cvc::relay_stream_link * {
      const auto it = links.find(pid);
      return it == links.end() ? nullptr : it->second;
    });
  }
  ~test_relay() { table.remove_finder(this); }
  void join(const std::string &pid) {
    std::lock_guard<std::mutex> lk(mu);
    joined.insert(pid);
  }

  cvc::relay_streams table;
  std::mutex mu;
  std::set<std::string> joined;
  std::map<std::string, cvc::relay_stream_link *> links; // set up before any frame
};

// One participant: its stream client, and its connection to the relay.
struct end_point {
  end_point(test_relay &r, std::string p, bool joined = true) : relay(r), pid(std::move(p)) {
    client = std::make_shared<room_stream_client>("room", pid);
    std::weak_ptr<room_stream_client> w = client;
    link = std::make_unique<pipe_link>([w](relay_stream_frame &&f) {
      if (const auto c = w.lock())
        c->on_frame(std::move(f));
    });
    r.links[pid] = link.get();
    if (joined)
      r.join(pid);
    client->attach([this, &r, l = link.get(), id = pid](relay_stream_frame f) {
      if (down)
        return std::size_t(0); // its link is gone, and the client not told yet
      r.table.on_frame(*l, id, std::string(), std::move(f));
      return std::size_t(1);
    });
  }
  ~end_point() { gone(); }
  // Its connection goes, as a transport's does: the table tells the other ends, and the client
  // loses its relay.
  void gone() {
    if (!link)
      return;
    client->detach("this host lost its relay");
    relay.table.link_gone(*link);
    link->stop();
    link.reset();
  }

  test_relay &relay;
  std::string pid;
  std::atomic<bool> down{false};
  std::shared_ptr<room_stream_client> client;
  std::unique_ptr<pipe_link> link;
};

// What an open came to.
struct opened {
  std::mutex mu;
  bool done = false;
  int answers = 0;
  room_stream_client::outcome o;
  room_stream_client::open_done fn() {
    return [this](const room_stream_client::outcome &out) {
      std::lock_guard<std::mutex> lk(mu);
      done = true;
      ++answers;
      o = out;
    };
  }
  bool wait(int ms = 10000) {
    return wait_until(
        [&] {
          std::lock_guard<std::mutex> lk(mu);
          return done;
        },
        ms);
  }
};

std::string pattern(std::size_t n) {
  std::string s(n, '\0');
  for (std::size_t i = 0; i < n; ++i)
    s[i] = static_cast<char>((i * 131 + i / 7) & 0xff);
  return s;
}

} // namespace

TEST(RoomStreamClient, AStreamCarriesBytesInOrderWithinTheWindow) {
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  opened op;
  room_stream_client::open_options opts;
  opts.tag = "offer-1";
  opts.max_chunk = 16 * 1024;
  const std::string h = a.client->open("bob", "the meta", opts, op.fn());
  ASSERT_EQ(h.size(), 3u + 32u);
  EXPECT_EQ(h.compare(0, 3, "rs:"), 0);

  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  EXPECT_EQ(o.handle, h) << "both ends name it by its id";
  EXPECT_EQ(o.from_pid, "alice") << "the relay says who opened it";
  EXPECT_EQ(o.meta, "the meta");
  EXPECT_EQ(o.tag, "offer-1");
  EXPECT_FALSE(op.done) << "no credit yet";
  room_stream_client::status st;
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_EQ(st.state, "offered");

  const std::uint64_t window = 64 * 1024;
  std::string error;
  ASSERT_TRUE(b.client->accept(h, window, error)) << error;
  ASSERT_TRUE(op.wait());
  EXPECT_TRUE(op.o.ok) << op.o.code << ": " << op.o.reason;
  EXPECT_EQ(op.o.handle, h);
  ASSERT_TRUE(wait_until([&] { return a.client->room_for(h) == window; }));

  // 1 MiB through a 64 KiB window: the sender waits for credit, which the reader's reads return.
  const std::string data = pattern(1u << 20);
  std::string got;
  std::string end_code;
  std::thread reader([&] {
    for (;;) {
      const room_stream_client::read_result rr = b.client->read(h);
      if (!rr.known)
        return;
      got += rr.bytes;
      if (rr.ended) {
        end_code = rr.code;
        return;
      }
      if (rr.bytes.empty())
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
  });
  std::size_t at = 0;
  while (at < data.size()) {
    std::size_t taken = 0;
    ASSERT_TRUE(a.client->send(h, std::string_view(data).substr(at), taken, error)) << error;
    EXPECT_LE(taken, window);
    at += taken;
    if (taken == 0)
      ASSERT_TRUE(wait_until([&] { return a.client->room_for(h) > 0; }));
  }
  EXPECT_TRUE(a.client->close(h, std::string(), std::string())) << "the opener's default: done";
  reader.join();
  EXPECT_EQ(got.size(), data.size());
  EXPECT_TRUE(got == data) << "in order, every byte";
  EXPECT_EQ(end_code, "done");
  EXPECT_LE(r.table.peak_stream_queued(), window) << "the relay held no more than the window";
  ASSERT_TRUE(a.client->status_of(h, st));
  EXPECT_EQ(st.state, "ended");
  EXPECT_EQ(st.sent, data.size());
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_EQ(st.received, data.size());
  EXPECT_EQ(st.code, "done");
  EXPECT_FALSE(a.client->close(h, std::string(), std::string())) << "it has ended";
}

TEST(RoomStreamClient, AReceiversRefusalIsFinal) {
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  opened op;
  const std::string h = a.client->open("bob", std::string(), {}, op.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  EXPECT_TRUE(b.client->close(o.handle, "refused", "not now"));
  ASSERT_TRUE(op.wait());
  EXPECT_FALSE(op.o.ok);
  EXPECT_EQ(op.o.code, "refused");
  EXPECT_EQ(op.o.reason, "not now");
  // Never offered again: only the relay's own refusal is retried.
  std::this_thread::sleep_for(std::chrono::milliseconds(conf::kStreamRetryMs * 2));
  EXPECT_FALSE(b.client->take_offer(o));
  EXPECT_EQ(op.answers, 1);
  room_stream_client::status st;
  ASSERT_TRUE(a.client->status_of(h, st));
  EXPECT_EQ(st.state, "ended");
  EXPECT_EQ(st.code, "refused");
}

TEST(RoomStreamClient, AnOpenTheRelayRefusesIsSentOnceMore) {
  test_relay r;
  end_point a(r, "alice"), b(r, "bob", /*joined=*/false);

  // The relay's roster has yet to list bob (arisrv reads it about five times a second): the open
  // is refused, and goes again 300 ms later, by which time it lists him.
  opened op;
  const std::string h = a.client->open("bob", std::string(), {}, op.fn());
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  r.join("bob");
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  EXPECT_EQ(o.handle, h);
  std::string error;
  ASSERT_TRUE(b.client->accept(o.handle, 0, error)) << error;
  ASSERT_TRUE(op.wait());
  EXPECT_TRUE(op.o.ok) << op.o.code << ": " << op.o.reason;
  room_stream_client::status st;
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_EQ(st.window, conf::kStreamWindowDefault) << "the default window";
  EXPECT_EQ(r.table.total_refused(), 1u);

  // Once only: refused twice, it ends refused with the relay's reason.
  end_point c(r, "carol", /*joined=*/false);
  opened twice;
  a.client->open("carol", std::string(), {}, twice.fn());
  ASSERT_TRUE(twice.wait());
  EXPECT_FALSE(twice.o.ok);
  EXPECT_EQ(twice.o.code, "refused");
  EXPECT_EQ(twice.o.reason, "both ends must be joined in the room");
  EXPECT_EQ(r.table.total_refused(), 3u);

  // Without retry: at once.
  opened once;
  room_stream_client::open_options no_retry;
  no_retry.retry = false;
  a.client->open("carol", std::string(), no_retry, once.fn());
  ASSERT_TRUE(once.wait());
  EXPECT_EQ(once.o.code, "refused");
  EXPECT_EQ(r.table.total_refused(), 4u);
}

TEST(RoomStreamClient, TheWindowBoundsWhatIsSentAndReadsGrantItBack) {
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  opened op;
  room_stream_client::open_options opts;
  opts.max_chunk = 1024;
  const std::string h = a.client->open("bob", std::string(), opts, op.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  std::string error;
  ASSERT_TRUE(b.client->accept(h, 4096, error));
  ASSERT_TRUE(op.wait());
  ASSERT_TRUE(op.o.ok);

  const std::string data = pattern(10000);
  std::size_t taken = 0;
  ASSERT_TRUE(a.client->send(h, data, taken, error));
  EXPECT_EQ(taken, 4096u) << "what the window allows, in chunks of 1 KiB";
  ASSERT_TRUE(a.client->send(h, data, taken, error));
  EXPECT_EQ(taken, 0u) << "the window is full";
  EXPECT_EQ(a.client->room_for(h), 0u);
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.waiting == 4096; }));

  // A quarter of the window read (and some left unread): granted back then, not before.
  room_stream_client::read_result rr = b.client->read(h, 1000);
  EXPECT_EQ(rr.bytes, data.substr(0, 1000));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(a.client->room_for(h), 0u) << "1000 read, under a quarter of 4096";
  rr = b.client->read(h, 100);
  EXPECT_EQ(rr.bytes, data.substr(1000, 100));
  ASSERT_TRUE(wait_until([&] { return a.client->room_for(h) == 1100; }));
  // Everything read: what is left is granted, so the sender is never held up by unread credit.
  rr = b.client->read(h);
  EXPECT_EQ(rr.bytes, data.substr(1100, 4096 - 1100));
  ASSERT_TRUE(wait_until([&] { return a.client->room_for(h) == 4096; }));
  ASSERT_TRUE(a.client->send(h, std::string_view(data).substr(4096), taken, error));
  EXPECT_EQ(taken, 4096u);
}

TEST(RoomStreamClient, AStreamWhoseOtherEndGoesEndsGone) {
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  opened op;
  const std::string h = a.client->open("bob", std::string(), {}, op.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  std::string error;
  ASSERT_TRUE(b.client->accept(h, 0, error));
  ASSERT_TRUE(op.wait());
  std::size_t taken = 0;
  ASSERT_TRUE(a.client->send(h, "partial", taken, error));
  EXPECT_EQ(taken, 7u);
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.waiting == 7; }));

  a.gone();
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.state == "ended"; }));
  EXPECT_EQ(st.code, "gone");
  // What came before is still read; then the end, found once.
  room_stream_client::read_result rr = b.client->read(h);
  EXPECT_EQ(rr.bytes, "partial");
  EXPECT_FALSE(rr.ended);
  rr = b.client->read(h);
  EXPECT_TRUE(rr.ended);
  EXPECT_TRUE(rr.first_end);
  EXPECT_EQ(rr.code, "gone");
  rr = b.client->read(h);
  EXPECT_TRUE(rr.ended);
  EXPECT_FALSE(rr.first_end);
  // And the end that went: its own streams ended when it lost its relay.
  ASSERT_TRUE(a.client->status_of(h, st));
  EXPECT_EQ(st.state, "ended");
  EXPECT_EQ(st.code, "gone");
  opened late;
  a.client->open("bob", std::string(), {}, late.fn());
  ASSERT_TRUE(late.wait(1000)) << "with no link, an open ends at once";
  EXPECT_EQ(late.o.code, "gone");
}

// A read takes the last bytes and grants credit back, and the send fails (the host's link went
// before it was told): the stream ends there, and a watcher that made the read is run again for
// that end, from within itself. It must not wait on itself.
TEST(RoomStreamClient, AReadWhoseCreditCannotGoEndsTheStreamWithoutWaitingOnItself) {
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  opened op;
  const std::string h = a.client->open("bob", std::string(), {}, op.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  std::string error;
  ASSERT_TRUE(b.client->accept(h, 4096, error));
  ASSERT_TRUE(op.wait());
  std::size_t taken = 0;
  ASSERT_TRUE(a.client->send(h, pattern(4096), taken, error));
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.waiting == 4096; }));

  b.down = true;
  auto got = std::make_shared<std::string>();
  auto runs = std::make_shared<std::atomic<int>>(0);
  auto finished = std::make_shared<std::atomic<bool>>(false);
  std::thread t([c = b.client, h, got, runs, finished] {
    c->watch(h, [c, h, got, runs] {
      ++*runs;
      const room_stream_client::read_result rr = c->read(h);
      *got += rr.bytes;
      return !rr.bytes.empty() || rr.ended;
    });
    *finished = true;
  });
  if (!wait_until([&] { return finished->load(); }, 5000)) {
    t.detach(); // stuck on itself: nothing will free it
    FAIL() << "the watcher waited on itself";
  }
  t.join();
  EXPECT_EQ(*got, pattern(4096)) << "the bytes that came are read";
  EXPECT_EQ(runs->load(), 1) << "it was through once it had them";
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_EQ(st.state, "ended");
  EXPECT_EQ(st.code, "gone");
}

// The relay refuses an offer no one answered in time (its credit deadline). Unlike a refusal of the
// open as it came, that is not sent again: the opener hears `refused` at once.
TEST(RoomStreamClient, AnOfferTheRelayGaveUpOnIsNotSentAgain) {
  cvc::relay_stream_limits lim;
  lim.credit_timeout = std::chrono::milliseconds(100);
  test_relay r(lim);
  end_point a(r, "alice"), b(r, "bob");
  opened op;
  a.client->open("bob", std::string(), {}, op.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  EXPECT_EQ(r.table.sweep(), 1u);
  ASSERT_TRUE(op.wait(2000));
  EXPECT_EQ(op.o.code, "refused");
  std::this_thread::sleep_for(std::chrono::milliseconds(conf::kStreamRetryMs * 2));
  EXPECT_FALSE(b.client->take_offer(o)) << "never offered again";
  EXPECT_EQ(op.answers, 1);
  EXPECT_EQ(r.table.total_opened(), 1u);
}

// A client's timers: each runs once its time comes, one cancelled first never does, and a client
// that goes takes its timers with it.
TEST(RoomStreamClient, TimersRunOnceAndACancelledOneNever) {
  auto c = std::make_shared<room_stream_client>("room", "alice");
  auto ran = std::make_shared<std::atomic<int>>(0);
  auto cancelled = std::make_shared<std::atomic<int>>(0);
  for (int i = 0; i < 100; ++i) {
    c->after(std::chrono::milliseconds(20), [ran] { ++*ran; });
    c->cancel_timer(c->after(std::chrono::milliseconds(20), [cancelled] { ++*cancelled; }));
  }
  ASSERT_TRUE(wait_until([&] { return ran->load() == 100; }, 5000));
  std::this_thread::sleep_for(std::chrono::milliseconds(50));
  EXPECT_EQ(cancelled->load(), 0);
  c->after(std::chrono::hours(1), [ran] { ++*ran; });
  c.reset(); // its hour-long timer goes with it, and its thread
  EXPECT_EQ(ran->load(), 100);
}

TEST(RoomStreamClient, OffersPastTheCapAndMetaPastFourKiBAreRefused) {
  cvc::relay_stream_limits lim;
  lim.streams_out = lim.streams_in = 64;
  lim.opens_per_minute = 1000;
  test_relay r(lim);
  std::vector<std::unique_ptr<opened>> ops; // outlives the clients, which answer what still waits
  opened big;
  end_point a(r, "alice"), b(r, "bob");
  for (std::size_t i = 0; i < conf::kStreamOffersMax + 1; ++i) {
    ops.push_back(std::make_unique<opened>());
    a.client->open("bob", std::string(), {}, ops.back()->fn());
  }
  ASSERT_TRUE(ops.back()->wait());
  EXPECT_EQ(ops.back()->o.code, "limit") << "the receiver's own cap";
  EXPECT_FALSE(ops.front()->done) << "the first still waits to be taken";

  std::string error;
  EXPECT_EQ(a.client->open("bob", std::string(5000, 'm'), {}, big.fn(), &error), "");
  EXPECT_NE(error.find("4096"), std::string::npos) << error;
  EXPECT_FALSE(big.done);
}

TEST(RoomStreamClient, MetaIsAMapOfTheApplicationsAndTheTag) {
  std::string meta, tag;
  EXPECT_TRUE(conf::parse_stream_meta(conf::stream_meta_wire("abc", "t-1"), meta, tag));
  EXPECT_EQ(meta, "abc");
  EXPECT_EQ(tag, "t-1");
  EXPECT_TRUE(conf::parse_stream_meta(conf::stream_meta_wire("", ""), meta, tag));
  EXPECT_EQ(meta, "");
  EXPECT_EQ(tag, "");
  // Another client's meta: the application's, as it came.
  EXPECT_FALSE(conf::parse_stream_meta("not cbor at all", meta, tag));
  EXPECT_EQ(meta, "not cbor at all");
  EXPECT_EQ(tag, "");
  EXPECT_EQ(conf::stream_handle(std::string(16, '\x01')), "rs:01010101010101010101010101010101");
  EXPECT_EQ(conf::stream_handle("short"), "");
}

// ── the verbs ──────────────────────────────────────────────────────────────────────────────────

namespace {

using cvc::ariadne::AppRuntime;

std::string val(cvc::app &app, const std::string &path) {
  return cvc::state::instance(app)(path).value();
}

// A document on a host joined to the test relay as PID.
struct host {
  host(test_relay &r, const std::string &pid, const std::string &prefix) : end(r, pid) {
    conf::register_room_stream_intrinsics(app);
    room_stream_client::install(app, end.client);
    art = std::make_unique<AppRuntime>(app, prefix);
  }
  ~host() { room_stream_client::install(app, nullptr); }
  // Start PROGRAM as an action; ended() says once it has.
  void start(const std::string &program) {
    how = "running";
    art->run_program(program, [this](const std::string &h) { how = h.empty() ? "ok" : h; });
  }
  bool ended() const { return how != "running"; }

  cvc::app app;
  end_point end;
  std::unique_ptr<AppRuntime> art;
  std::string how = "idle";
};

// Drain both hosts until PRED holds.
bool drain_until(std::initializer_list<host *> hosts, const std::function<bool()> &pred,
                 int seconds = 30) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
  while (!pred()) {
    if (std::chrono::steady_clock::now() >= until)
      return false;
    for (host *h : hosts)
      h->art->drain();
    std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

} // namespace

TEST(AriadneRoomStreams, TheVerbsCarryAPickedFileBetweenTwoDocuments) {
  test_relay r;
  host a(r, "alice", "ui.a"), b(r, "bob", "ui.b");
  const std::string data = pattern(300 * 1024);
  const std::string file = cvc::ariadne::picked_files(a.app).add(
      cvc::ariadne::memory_file_source("f.bin", data, "application/octet-stream"));
  ASSERT_EQ(file, "file:1");

  a.start(R"((begin
    (set h (room-stream-open "bob" (dict "tth" "T" "start" 0 "length" 307200) (dict "tag" "offer-7")))
    (state-set "h" h)
    (state-set "sent" (room-stream-file-send h "file:1" 0 307200))
    (room-stream-writable h 10)
    (state-set "tail" (room-stream-send h (string.encode "tail")))
    (state-set "closed" (room-stream-close h))
    (state-set "after" (get-attr (room-stream-status h) "state"))))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return !b.end.client->statuses().empty(); }))
      << "the offer reaches bob";
  EXPECT_FALSE(a.ended()) << "the open waits for bob's credit";

  b.start(R"((begin
    (set h (on-room-stream (lambda (h from meta)
      (state-set "from" from)
      (state-set "tth" (get-attr meta "tth"))
      (state-set "length" (get-attr meta "length"))
      (state-set "tag" (get-attr (room-stream-status h) "tag"))
      (room-stream-accept h 65536)
      h)))
    (state-set "none" (if (on-room-stream (lambda (h from meta) 1)) "some" "none"))
    (set all (string.encode ""))
    (set chunk (room-stream-read h))
    (while chunk
      (set all (bytes.concat all chunk))
      (set chunk (room-stream-read h)))
    (state-set "total" (bytes.length all))
    (state-set "sha" (sha256-hex all))
    (state-set "end" (get-attr (room-stream-status h) "code"))))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return a.ended() && b.ended(); }))
      << "a: " << a.how << ", b: " << b.how;
  EXPECT_EQ(a.how, "ok");
  EXPECT_EQ(b.how, "ok");
  EXPECT_EQ(val(a.app, "ui.a.sent"), "307200");
  EXPECT_EQ(val(a.app, "ui.a.tail"), "4");
  EXPECT_EQ(val(a.app, "ui.a.closed"), "true");
  EXPECT_EQ(val(a.app, "ui.a.after"), "ended");
  EXPECT_EQ(val(b.app, "ui.b.from"), "alice");
  EXPECT_EQ(val(b.app, "ui.b.tth"), "T") << "the opener's meta, as the value it was";
  EXPECT_EQ(val(b.app, "ui.b.length"), "307200");
  EXPECT_EQ(val(b.app, "ui.b.tag"), "offer-7");
  EXPECT_EQ(val(b.app, "ui.b.none"), "none") << "no other offer waits";
  EXPECT_EQ(val(b.app, "ui.b.total"), std::to_string(data.size() + 4));
  const std::string whole = data + "tail";
  EXPECT_EQ(val(b.app, "ui.b.sha"),
            cvc::sha256_hex(reinterpret_cast<const unsigned char *>(whole.data()), whole.size()));
  EXPECT_EQ(val(b.app, "ui.b.end"), "done");
  EXPECT_LE(r.table.peak_stream_queued(), 65536u);
}

// (room-stream-writable H SECONDS) with SECONDS past any timer's reach waits as if there were none.
TEST(AriadneRoomStreams, AWaitPastAnyTimersReachStillWaits) {
  test_relay r;
  host a(r, "alice", "ui.a"), b(r, "bob", "ui.b");
  a.start(R"((begin
    (set h (room-stream-open "bob"))
    (state-set "took" (room-stream-send h (string.encode (string.join (list "0123456789" "0123456789") ""))))
    (state-set "again" (room-stream-send h "x"))
    (state-set "writable" (room-stream-writable h 1e300))))");
  room_stream_client::offer o;
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return b.end.client->take_offer(o); }));
  std::string error;
  ASSERT_TRUE(b.end.client->accept(o.handle, 16, error));
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return val(a.app, "ui.a.again") == "0"; }));
  std::this_thread::sleep_for(std::chrono::milliseconds(100));
  for (int i = 0; i < 5; ++i)
    a.art->drain();
  EXPECT_FALSE(a.ended()) << "still waiting for credit: " << a.how;
  b.end.client->read(o.handle); // the window's 16 bytes: their credit comes back
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return a.ended(); }));
  EXPECT_EQ(a.how, "ok");
  EXPECT_EQ(val(a.app, "ui.a.took"), "16");
  EXPECT_EQ(val(a.app, "ui.a.writable"), "true");
}

TEST(AriadneRoomStreams, AStreamCutShortRaisesWhereItIsRead) {
  test_relay r;
  host a(r, "alice", "ui.a"), b(r, "bob", "ui.b");
  a.start(R"((begin
    (set h (room-stream-open "bob"))
    (state-set "h" h)
    (state-set "took" (room-stream-send h "some bytes"))))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return !b.end.client->statuses().empty(); }));
  b.start(R"((on-room-stream (lambda (h from meta) (state-set "h" h) (room-stream-accept h))))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return a.ended() && b.ended(); }));
  ASSERT_EQ(a.how, "ok");
  EXPECT_EQ(val(a.app, "ui.a.took"), "10");
  room_stream_client::status st;
  const std::string h = val(b.app, "ui.b.h");
  ASSERT_TRUE(wait_until([&] { return b.end.client->status_of(h, st) && st.waiting == 10; }));

  a.end.gone(); // alice's connection goes: bob's stream ends gone, short of a `done`
  b.start(R"((begin
    (state-set "first" (bytes.decode (room-stream-read (state-get "h"))))
    (state-set "code" (try (begin (room-stream-read (state-get "h")) "no error")
                         (catch (RuntimeError e) (get-attr e "code"))))
    (state-set "data" (try (on-room-stream-data (state-get "h") (lambda (h d) "called"))
                         (catch (RuntimeError e) (get-attr e "code"))))))");
  ASSERT_TRUE(drain_until({&b}, [&] { return b.ended(); }));
  EXPECT_EQ(b.how, "ok");
  EXPECT_EQ(val(b.app, "ui.b.first"), "some bytes") << "what came before it ended";
  EXPECT_EQ(val(b.app, "ui.b.code"), "gone") << "never taken for a whole stream";
  EXPECT_EQ(val(b.app, "ui.b.data"), "gone");
}

TEST(AriadneRoomStreams, OnRoomStreamDataTakesWhatCameAndTellsTheEndOnce) {
  test_relay r;
  host a(r, "alice", "ui.a"), b(r, "bob", "ui.b");
  a.start(R"((begin
    (set h (room-stream-open "bob" "hello"))
    (room-stream-send h "one ")
    (room-stream-send h "two")
    (room-stream-close h)))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return !b.end.client->statuses().empty(); }));
  b.start(R"((on-room-stream (lambda (h from meta)
    (state-set "h" h) (state-set "meta" meta) (room-stream-accept h))))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return a.ended() && b.ended(); }));
  ASSERT_EQ(a.how, "ok");
  EXPECT_EQ(val(b.app, "ui.b.meta"), "hello");
  const std::string h = val(b.app, "ui.b.h");
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.end.client->status_of(h, st) && st.state == "ended"; }));
  b.start(R"((begin
    (set got (list))
    (set h (state-get "h"))
    (on-room-stream-data h (lambda (h d) (append got (bytes.decode d))))
    (on-room-stream-data h (lambda (h d) (append got (if d "data" "end"))))
    (state-set "again" (if (on-room-stream-data h (lambda (h d) "called")) "called" "nil"))
    (state-set "got" (string.join got "|"))))");
  ASSERT_TRUE(drain_until({&b}, [&] { return b.ended(); }));
  EXPECT_EQ(b.how, "ok");
  EXPECT_EQ(val(b.app, "ui.b.got"), "one two|end");
  EXPECT_EQ(val(b.app, "ui.b.again"), "nil") << "the end is told once";
}

TEST(AriadneRoomStreams, TheVerbsSayWhatIsWrong) {
  test_relay r;
  host a(r, "alice", "ui.a");
  a.start(R"((begin
    (state-set "refused" (try (room-stream-open "nobody") (catch (RuntimeError e) (get-attr e "code"))))
    (state-set "unknown" (try (room-stream-send "rs:00000000000000000000000000000000" "x")
                           (catch (RuntimeError e) (get-attr e "code"))))
    (state-set "status" (if (room-stream-status "rs:nope") "some" "nil"))
    (state-set "code" (try (room-stream-close "rs:00" "nonsense") (catch (ValueError e) "ValueError")))
    (state-set "opt" (try (room-stream-open "bob" nil (dict "colour" 1)) (catch (ValueError e) "ValueError")))
    (state-set "list" (length (room-stream-list)))))");
  ASSERT_TRUE(drain_until({&a}, [&] { return a.ended(); }));
  EXPECT_EQ(a.how, "ok");
  EXPECT_EQ(val(a.app, "ui.a.refused"), "refused") << "after its one retry";
  EXPECT_EQ(val(a.app, "ui.a.unknown"), "unknown");
  EXPECT_EQ(val(a.app, "ui.a.status"), "nil");
  EXPECT_EQ(val(a.app, "ui.a.code"), "ValueError");
  EXPECT_EQ(val(a.app, "ui.a.opt"), "ValueError");
  EXPECT_EQ(val(a.app, "ui.a.list"), "1") << "the refused open, ended";

  // No relay joined: every verb says so.
  cvc::app lone;
  conf::register_room_stream_intrinsics(lone);
  AppRuntime art(lone, "ui.l");
  std::string how = "running";
  art.run_program(R"((state-set "code" (try (room-stream-open "bob")
                                         (catch (RuntimeError e) (get-attr e "code")))))",
                  [&](const std::string &h) { how = h.empty() ? "ok" : h; });
  ASSERT_TRUE(wait_until([&] {
    art.drain();
    return how != "running";
  }));
  EXPECT_EQ(how, "ok");
  EXPECT_EQ(val(lone, "ui.l.code"), "unavailable");
}

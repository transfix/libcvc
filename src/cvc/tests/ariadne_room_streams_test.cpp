// Relay byte streams in a client (cvc/ariadne/conference/room_streams.h; RELAY_STREAMS.md §1.7,
// X8b): two hosts' stream clients joined through a relay's own stream table (relay_streams.h) by
// in-process links, each drained by a writer thread as a transport's connection is, and the
// room-stream-* verbs in two documents.

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/conference/room_calls.h>
#include <cvc/ariadne/conference/room_streams.h>
#include <cvc/ariadne/files.h>
#include <cvc/core/app.h>
#include <cvc/state/relay_stream_e2ee.h>
#include <cvc/state/relay_streams.h>
#include <cvc/state/state.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/state/state_device_key.h>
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
  // The device key it publishes for PID (room_net.h's participants.<pid>.device.key).
  void publish(const std::string &pid, const std::string &key) {
    std::lock_guard<std::mutex> lk(mu);
    published[pid] = key;
  }
  std::string published_key(const std::string &pid) {
    std::lock_guard<std::mutex> lk(mu);
    const auto it = published.find(pid);
    return it == published.end() ? std::string() : it->second;
  }
  // Every StreamOpen meta and StreamData bytes the relay carried.
  std::string carried() {
    std::lock_guard<std::mutex> lk(mu);
    return seen;
  }

  cvc::relay_streams table;
  std::mutex mu;
  std::set<std::string> joined;
  std::map<std::string, std::string> published;
  std::string seen;
  std::map<std::string, cvc::relay_stream_link *> links; // set up before any frame
};

// One participant: its stream client, and its connection to the relay.
struct end_point {
  end_point(test_relay &r, std::string p, bool joined = true) : relay(r), pid(std::move(p)) {
    client = std::make_shared<room_stream_client>("room", pid);
    std::weak_ptr<room_stream_client> w = client;
    link = std::make_unique<pipe_link>([this, w](relay_stream_frame &&f) {
      if (!tapped(tap_in, f))
        return; // a relay that drops it on the way
      if (const auto c = w.lock())
        c->on_frame(std::move(f));
    });
    r.links[pid] = link.get();
    if (joined)
      r.join(pid);
    client->attach([this, &r, l = link.get(), id = pid](relay_stream_frame f) {
      if (down)
        return std::size_t(0); // its link is gone, and the client not told yet
      if (!tapped(tap_out, f))
        return std::size_t(1);
      {
        std::lock_guard<std::mutex> lk(r.mu);
        r.seen += f.meta + f.bytes;
      }
      r.table.on_frame(*l, id, std::string(), std::move(f));
      return std::size_t(1);
    });
  }
  // This end encrypts its streams with a device key the relay publishes for it.
  void encrypt(char seed) {
    key = cvc::state_device_signer::derive(std::string(32, seed), "ws://relay.test:7700");
    relay.publish(pid, key ? key->public_key() : std::string());
    client->set_e2ee(key, [&r = relay](const std::string &p) { return r.published_key(p); });
  }
  // What a relay that lies does to a frame on its way from this end (tap_out) or to it (tap_in):
  // false drops it. Set before the frames it means to change.
  using tap_fn = std::function<bool(relay_stream_frame &)>;
  bool tapped(const tap_fn &tap, relay_stream_frame &f) {
    std::lock_guard<std::mutex> lk(tap_mu);
    return !tap || tap(f);
  }
  void set_tap(tap_fn in, tap_fn out) {
    std::lock_guard<std::mutex> lk(tap_mu);
    tap_in = std::move(in);
    tap_out = std::move(out);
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
  std::shared_ptr<const cvc::state_device_signer> key;
  std::mutex tap_mu;
  tap_fn tap_in, tap_out;
  std::shared_ptr<room_stream_client> client;
  std::unique_ptr<pipe_link> link;
};

// What an open came to. Its answer is kept where the callback can still reach it after the test
// is through with this (an open still waiting is answered `gone` as its hosts go).
struct opened {
  struct box {
    std::mutex mu;
    bool done = false;
    int answers = 0;
    room_stream_client::outcome o;
  };
  std::shared_ptr<box> b = std::make_shared<box>();
  bool &done = b->done;
  int &answers = b->answers;
  room_stream_client::outcome &o = b->o;
  room_stream_client::open_done fn() {
    return [b = b](const room_stream_client::outcome &out) {
      std::lock_guard<std::mutex> lk(b->mu);
      b->done = true;
      ++b->answers;
      b->o = out;
    };
  }
  bool wait(int ms = 10000) {
    return wait_until(
        [&] {
          std::lock_guard<std::mutex> lk(b->mu);
          return b->done;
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

// ── end to end (X9) ────────────────────────────────────────────────────────────────────────────

namespace {

// A build configured with libsodium and OpenSSL runs these with CVC_REQUIRE_E2EE set (the tests'
// CMakeLists): there they must run, never skip.
#define REQUIRE_E2EE()                                                                             \
  if (!cvc::relay_stream_e2ee_available()) {                                                       \
    if (std::getenv("CVC_REQUIRE_E2EE"))                                                           \
      FAIL() << "built with libsodium and OpenSSL, yet end-to-end encryption is unavailable";      \
    GTEST_SKIP() << "built without libsodium or device keys (OpenSSL)";                            \
  }

// Open an encrypted stream from A to B and have B accept it: the handle, or "" (with A's outcome in
// OP).
std::string open_and_accept(end_point &a, end_point &b, opened &op, const std::string &meta,
                            std::uint64_t window = 0) {
  const std::string h = a.client->open(b.pid, meta, {}, op.fn());
  room_stream_client::offer o;
  if (!wait_until([&] { return b.client->take_offer(o) || op.done; }) || op.done)
    return std::string();
  std::string error;
  if (!b.client->accept(o.handle, window, error))
    return std::string();
  return op.wait() && op.o.ok ? h : std::string();
}

} // namespace

TEST(RoomStreamClient, AnEncryptedStreamCarriesOnlyCiphertextAndBothEndsShowOneFingerprint) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  ASSERT_TRUE(a.client->e2ee() && b.client->e2ee());

  opened op;
  room_stream_client::open_options opts;
  opts.tag = "offer-9";
  opts.max_chunk = 16 * 1024;
  const std::string h = a.client->open("bob", "secret meta", opts, op.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));
  EXPECT_EQ(o.meta, "secret meta") << "the program gets the meta, decrypted";
  EXPECT_EQ(o.tag, "offer-9") << "the tag stays plain, for the relay's program";
  EXPECT_FALSE(op.done) << "the open waits for the program's accept";
  std::string error;
  ASSERT_TRUE(b.client->accept(h, 64 * 1024, error)) << error;
  ASSERT_TRUE(op.wait());
  ASSERT_TRUE(op.o.ok) << op.o.code << ": " << op.o.reason;

  const std::string data = "MARKER-" + pattern(512 * 1024);
  std::string got, end_code;
  std::thread reader([&] {
    for (;;) {
      const room_stream_client::read_result rr = b.client->read(h);
      got += rr.bytes;
      if (!rr.known || rr.ended) {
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
    at += taken;
    if (taken == 0)
      ASSERT_TRUE(wait_until([&] { return a.client->room_for(h) > 0; }));
  }
  EXPECT_TRUE(a.client->close(h, std::string(), std::string()));
  reader.join();
  EXPECT_TRUE(got == data) << got.size() << " of " << data.size();
  EXPECT_EQ(end_code, "done") << "its last message came";
  EXPECT_LE(r.table.peak_stream_queued(), 64u * 1024u);

  const std::string carried = r.carried();
  EXPECT_EQ(carried.find("secret meta"), std::string::npos) << "the relay never saw the meta";
  EXPECT_EQ(carried.find("MARKER-"), std::string::npos) << "nor the bytes";
  EXPECT_NE(carried.find("offer-9"), std::string::npos) << "only the tag";

  const std::string fp = a.client->fingerprint(h);
  EXPECT_EQ(fp.size(), 47u);
  EXPECT_EQ(fp, b.client->fingerprint(h));
  EXPECT_EQ(fp, cvc::x9_fingerprint(a.key->public_key(), b.key->public_key()));
  room_stream_client::status st;
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_TRUE(st.e2ee);
  EXPECT_EQ(st.received, data.size()) << "counted in plaintext";
}

TEST(RoomStreamClient, ARelayThatPublishesAnotherDeviceKeyIsCaughtAtEitherEnd) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  const auto mallory =
      cvc::state_device_signer::derive(std::string(32, 'm'), "ws://relay.test:7700");

  // It publishes its own key for alice: bob checks her hello against it, and closes the stream.
  r.publish("alice", mallory->public_key());
  opened op;
  a.client->open("bob", "meta", {}, op.fn());
  ASSERT_TRUE(op.wait());
  EXPECT_EQ(op.o.code, "error");
  EXPECT_NE(op.o.reason.find("not the one the relay published"), std::string::npos) << op.o.reason;
  room_stream_client::offer o;
  EXPECT_FALSE(b.client->take_offer(o)) << "the program is never offered it";

  // It publishes its own key for bob: alice checks bob's answer, and ends it before any meta goes.
  r.publish("alice", a.key->public_key());
  r.publish("bob", mallory->public_key());
  opened op2;
  const std::string h = a.client->open("bob", "the meta", {}, op2.fn());
  ASSERT_TRUE(op2.wait());
  EXPECT_EQ(op2.o.code, "error");
  EXPECT_NE(op2.o.reason.find("bob"), std::string::npos) << op2.o.reason;
  EXPECT_EQ(r.carried().find("the meta"), std::string::npos);
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.state == "ended"; }));
  EXPECT_EQ(st.code, "error") << "and bob hears why";
}

TEST(RoomStreamClient, AnEncryptedStreamCutShortOrMissingAChunkIsCaught) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');

  // A relay that passes the opener's `done` on but drops its last message.
  opened op;
  const std::string h = open_and_accept(a, b, op, "m");
  ASSERT_NE(h, "");
  std::size_t taken = 0;
  std::string error;
  ASSERT_TRUE(a.client->send(h, "most of it", taken, error));
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.waiting == 10; }));
  a.set_tap(nullptr,
            [](relay_stream_frame &f) { return f.type != relay_stream_frame::kind::data; });
  EXPECT_TRUE(a.client->close(h, "done", std::string()));
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.state == "ended"; }));
  room_stream_client::read_result rr = b.client->read(h);
  EXPECT_EQ(rr.bytes, "most of it");
  rr = b.client->read(h);
  ASSERT_TRUE(rr.ended);
  EXPECT_EQ(rr.code, "error") << "a `done` without its last message is not whole";
  EXPECT_NE(rr.reason.find("cut short"), std::string::npos) << rr.reason;

  // A relay that drops a chunk and numbers the rest to hide it.
  a.set_tap(nullptr, nullptr);
  opened op2;
  const std::string h2 = open_and_accept(a, b, op2, "m");
  ASSERT_NE(h2, "");
  int data_seen = 0;
  b.set_tap(
      [&data_seen](relay_stream_frame &f) {
        if (f.type != relay_stream_frame::kind::data)
          return true;
        ++data_seen;
        if (data_seen == 2) // seq 0 is the meta; this is the first chunk sent
          return false;
        if (data_seen > 2)
          --f.seq;
        return true;
      },
      nullptr);
  for (const char *part : {"one", "two", "three"}) {
    ASSERT_TRUE(a.client->send(h2, part, taken, error));
    ASSERT_EQ(taken, std::strlen(part));
  }
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h2, st) && st.state == "ended"; }));
  EXPECT_EQ(st.code, "error");
  EXPECT_NE(st.reason.find("did not decrypt"), std::string::npos) << st.reason;
  ASSERT_TRUE(wait_until([&] { return a.client->status_of(h2, st) && st.state == "ended"; }))
      << "the opener hears it";
  EXPECT_EQ(st.code, "error");
}

TEST(RoomStreamClient, AnEncryptingHostRefusesAPlainOrStrippedOffer) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  b.encrypt('b');
  // alice has no device key: her stream is plain, and bob takes none.
  opened op;
  a.client->open("bob", "m", {}, op.fn());
  ASSERT_TRUE(op.wait());
  EXPECT_EQ(op.o.code, "refused");
  EXPECT_NE(op.o.reason.find("only end-to-end encrypted"), std::string::npos) << op.o.reason;

  // A relay that strips the handshake from an encrypted open, to read it: refused the same.
  a.encrypt('a');
  a.set_tap(nullptr, [](relay_stream_frame &f) {
    if (f.type == relay_stream_frame::kind::open) {
      std::string meta, tag;
      conf::parse_stream_meta(f.meta, meta, tag);
      f.meta = conf::stream_meta_wire(meta, tag);
    }
    return true;
  });
  opened op2;
  a.client->open("bob", "m", {}, op2.fn());
  ASSERT_TRUE(op2.wait());
  EXPECT_EQ(op2.o.code, "refused");
}

TEST(RoomStreamClient, AHandshakeWaitsForThePeersKeyAndEndsWithoutOne) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  a.client->set_waits(std::chrono::milliseconds(400), std::chrono::milliseconds(30000));
  b.client->set_waits(std::chrono::milliseconds(400), std::chrono::milliseconds(30000));

  // alice's key is published a little after her open reaches bob: he waits for it.
  const std::string alice_key = r.published_key("alice");
  r.publish("alice", std::string());
  opened op;
  const std::string h = a.client->open("bob", "m", {}, op.fn());
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st); }));
  EXPECT_EQ(st.state, "opening") << "checking alice's handshake";
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  r.publish("alice", alice_key);
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return b.client->take_offer(o); }));

  // Never published: the stream ends once the wait is over.
  r.publish("alice", std::string());
  opened op2;
  a.client->open("bob", "m", {}, op2.fn());
  ASSERT_TRUE(op2.wait(3000));
  EXPECT_EQ(op2.o.code, "error");
  EXPECT_NE(op2.o.reason.find("no device key is published for alice"), std::string::npos)
      << op2.o.reason;
}

// A relay that strips the receiver's half of the handshake from its first credit, and one that
// strips the opener's half from an open bound for a host without a device key: the opener ends the
// stream before a byte of it goes, either way.
TEST(RoomStreamClient, AStrippedHandshakeEndsTheStreamBeforeAnythingGoes) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  a.set_tap(
      [](relay_stream_frame &f) {
        if (f.type == relay_stream_frame::kind::credit)
          f.handshake.clear();
        return true;
      },
      nullptr);
  opened op;
  a.client->open("bob", "secret meta", {}, op.fn());
  ASSERT_TRUE(op.wait());
  EXPECT_EQ(op.o.code, "error");
  EXPECT_NE(op.o.reason.find("did not answer the end-to-end handshake"), std::string::npos)
      << op.o.reason;
  EXPECT_EQ(r.carried().find("secret meta"), std::string::npos);

  // carol has no device key. The relay strips alice's hello so carol takes the open as plain and
  // accepts it: alice, who asked for an encrypted stream, sends nothing on it.
  end_point c(r, "carol");
  a.set_tap(nullptr, [](relay_stream_frame &f) {
    if (f.type == relay_stream_frame::kind::open) {
      std::string meta, tag;
      conf::parse_stream_meta(f.meta, meta, tag);
      f.meta = conf::stream_meta_wire(meta, tag);
    }
    return true;
  });
  opened op2;
  const std::string h = a.client->open("carol", "secret meta", {}, op2.fn());
  room_stream_client::offer o;
  ASSERT_TRUE(wait_until([&] { return c.client->take_offer(o); }));
  std::string error;
  ASSERT_TRUE(c.client->accept(o.handle, 0, error)) << error;
  ASSERT_TRUE(op2.wait());
  EXPECT_EQ(op2.o.code, "error");
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return c.client->status_of(h, st) && st.state == "ended"; }));
  EXPECT_EQ(st.received, 0u);
  EXPECT_EQ(r.carried().find("secret meta"), std::string::npos);
}

// A host without a device key, offered an encrypted stream as it was sent: it refuses it, since it
// could not answer the handshake, and the opener hears why.
TEST(RoomStreamClient, AHostWithoutADeviceKeyRefusesAnEncryptedOffer) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  opened op;
  a.client->open("bob", "secret meta", {}, op.fn());
  ASSERT_TRUE(op.wait());
  EXPECT_EQ(op.o.code, "refused");
  EXPECT_NE(op.o.reason.find("cannot open an end-to-end encrypted stream"), std::string::npos)
      << op.o.reason;
  room_stream_client::offer o;
  EXPECT_FALSE(b.client->take_offer(o)) << "never offered to its program";
  EXPECT_EQ(r.carried().find("secret meta"), std::string::npos);
}

// The opener's first message never comes after the handshake credit went: the receiver refuses the
// stream once its offer wait is over, rather than keeping a place for it.
TEST(RoomStreamClient, AStreamWhoseFirstMessageNeverComesIsRefused) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  b.client->set_waits(std::chrono::milliseconds(conf::kStreamKeyWaitMs),
                      std::chrono::milliseconds(300));
  a.set_tap(nullptr,
            [](relay_stream_frame &f) { return f.type != relay_stream_frame::kind::data; });
  opened op;
  const std::string h = a.client->open("bob", "m", {}, op.fn());
  room_stream_client::status st;
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st); }));
  ASSERT_TRUE(op.wait(3000));
  EXPECT_EQ(op.o.code, "refused");
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_EQ(st.state, "ended");
  EXPECT_NE(st.reason.find("first message did not come"), std::string::npos) << st.reason;
  room_stream_client::offer o;
  EXPECT_FALSE(b.client->take_offer(o)) << "never offered";
}

// A relay that changes the admission tag on the way: the receiver's check of the opener's
// handshake fails, since both sign the tag as they have it.
TEST(RoomStreamClient, ATagChangedOnTheWayFailsTheHandshake) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  a.set_tap(nullptr, [](relay_stream_frame &f) {
    if (f.type == relay_stream_frame::kind::open) {
      std::string meta, tag, hello;
      conf::parse_stream_meta(f.meta, meta, tag, &hello);
      f.meta = conf::stream_meta_wire(meta, "offer-for-someone-else", hello);
    }
    return true;
  });
  opened op;
  room_stream_client::open_options opts;
  opts.tag = "offer-1";
  a.client->open("bob", "m", opts, op.fn());
  ASSERT_TRUE(op.wait());
  EXPECT_EQ(op.o.code, "error");
  EXPECT_NE(op.o.reason.find("not signed"), std::string::npos) << op.o.reason;
}

// An encrypted stream's window is at least kStreamWindowMinE2ee, and its max_chunk must hold its
// first frame (the header and the meta).
TEST(RoomStreamClient, AnEncryptedStreamsWindowAndChunkHoldWhatItNeeds) {
  REQUIRE_E2EE();
  test_relay r;
  end_point a(r, "alice"), b(r, "bob");
  a.encrypt('a');
  b.encrypt('b');
  opened op;
  const std::string h = open_and_accept(a, b, op, "m", /*window=*/20);
  ASSERT_NE(h, "") << op.o.code << ": " << op.o.reason;
  room_stream_client::status st;
  ASSERT_TRUE(b.client->status_of(h, st));
  EXPECT_EQ(st.window, conf::kStreamWindowMinE2ee);
  std::size_t taken = 0;
  std::string error;
  ASSERT_TRUE(a.client->send(h, pattern(100), taken, error));
  EXPECT_EQ(taken, 100u) << "a small window still moves bytes";
  EXPECT_TRUE(a.client->close(h, std::string(), std::string()));
  ASSERT_TRUE(wait_until([&] { return b.client->status_of(h, st) && st.state == "ended"; }));
  EXPECT_EQ(st.code, "done") << "its last message fit";

  room_stream_client::open_options tiny; // not `small`: Windows' rpcndr.h defines it as char
  tiny.max_chunk = 64;
  opened op2;
  EXPECT_EQ(a.client->open("bob", std::string(100, 'm'), tiny, op2.fn(), &error), "");
  EXPECT_NE(error.find("too small"), std::string::npos) << error;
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

TEST(AriadneRoomStreams, WithDeviceKeysTheVerbsEncryptAndShowOneFingerprint) {
  REQUIRE_E2EE();
  test_relay r;
  host a(r, "alice", "ui.a"), b(r, "bob", "ui.b");
  a.end.encrypt('a');
  b.end.encrypt('b');
  a.start(R"((begin
    (set h (room-stream-open "bob" (dict "tth" "T" "length" 6) (dict "tag" "offer-3")))
    (state-set "e2ee" (get-attr (room-stream-status h) "e2ee"))
    (state-set "fp" (room-stream-fingerprint h))
    (room-stream-send h "secret")
    (room-stream-close h)))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return !b.end.client->statuses().empty(); }));
  b.start(R"((begin
    (set h (on-room-stream (lambda (h from meta)
      (state-set "tth" (get-attr meta "tth"))
      (room-stream-accept h)
      h)))
    (while (not h)
      (sleep 0.01)
      (set h (on-room-stream (lambda (h from meta) (state-set "tth" (get-attr meta "tth"))
                                                   (room-stream-accept h) h))))
    (state-set "fp" (room-stream-fingerprint h))
    (state-set "got" (bytes.decode (room-stream-read h)))
    (state-set "end" (if (room-stream-read h) "more" "done"))))");
  ASSERT_TRUE(drain_until({&a, &b}, [&] { return a.ended() && b.ended(); }))
      << "a: " << a.how << ", b: " << b.how;
  EXPECT_EQ(a.how, "ok");
  EXPECT_EQ(b.how, "ok");
  EXPECT_EQ(val(a.app, "ui.a.e2ee"), "true");
  EXPECT_EQ(val(b.app, "ui.b.tth"), "T") << "the meta, decrypted for the program";
  EXPECT_EQ(val(b.app, "ui.b.got"), "secret");
  EXPECT_EQ(val(b.app, "ui.b.end"), "done");
  EXPECT_EQ(val(a.app, "ui.a.fp").size(), 47u);
  EXPECT_EQ(val(a.app, "ui.a.fp"), val(b.app, "ui.b.fp")) << "what the two users compare";
  EXPECT_EQ(r.carried().find("secret"), std::string::npos);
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
    (state-set "origin" (try (room-stream-send "rs:00000000000000000000000000000000" "x")
                          (catch (RuntimeError e) (get-attr e "origin"))))
    (state-set "status" (if (room-stream-status "rs:nope") "some" "nil"))
    (state-set "code" (try (room-stream-close "rs:00" "nonsense") (catch (ValueError e) "ValueError")))
    (state-set "opt" (try (room-stream-open "bob" nil (dict "colour" 1)) (catch (ValueError e) "ValueError")))
    (state-set "list" (length (room-stream-list)))))");
  ASSERT_TRUE(drain_until({&a}, [&] { return a.ended(); }));
  EXPECT_EQ(a.how, "ok");
  EXPECT_EQ(val(a.app, "ui.a.refused"), "refused") << "after its one retry";
  EXPECT_EQ(val(a.app, "ui.a.unknown"), "unknown");
  EXPECT_EQ(val(a.app, "ui.a.origin"), "builtin") << "a built-in's, not the verb's name";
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

// An exception a relay verb raises has an origin ARIADNE_SPEC.md 11.3 lists, not the verb's name:
// "builtin" for a plain verb's, "async" for an async verb's, in init: too, where those block.
TEST(AriadneRoomStreams, InInitTheRelayVerbsRaiseWithTheLanguagesOrigins) {
  cvc::app lone;
  conf::register_room_stream_intrinsics(lone);
  conf::register_room_call_intrinsics(lone);
  std::vector<std::string> errs;
  ASSERT_TRUE(cvc::ariadne::run_init(lone, "ui.l", R"((begin
    (state-set "open" (try (room-stream-open "bob") (catch (RuntimeError e) (get-attr e "origin"))))
    (state-set "send" (try (room-stream-send "rs:00000000000000000000000000000000" "x")
                        (catch (RuntimeError e) (get-attr e "origin"))))
    (state-set "call" (try (room-call "f") (catch (RuntimeError e) (get-attr e "origin"))))
    (state-set "code" (try (room-call "f") (catch (RuntimeError e) (get-attr e "code"))))))",
                                     &errs))
      << (errs.empty() ? std::string("(no error)") : errs[0]);
  EXPECT_EQ(val(lone, "ui.l.code"), "unavailable") << "no relay joined";
  EXPECT_EQ(val(lone, "ui.l.send"), "builtin");
  EXPECT_EQ(val(lone, "ui.l.open"), "async");
  EXPECT_EQ(val(lone, "ui.l.call"), "async");
}

// The relay's stream table and its host's hooks (cvc/state/relay_streams.h; RELAY_STREAMS.md §3,
// X8c): the host's say on each open after the admit hook's (set_host_admit, answer_admit), its
// cap on a stream's rate, and its word of each close (set_on_closed). The table runs over links
// with no writer: each test takes what was queued for an end.

#include <chrono>
#include <cvc/state/relay_streams.h>
#include <gtest/gtest.h>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using cvc::relay_stream_closed;
using cvc::relay_stream_code;
using cvc::relay_stream_frame;
using cvc::relay_stream_request;
using cvc::relay_stream_verdict;
using frame_kind = relay_stream_frame::kind;
using ms = std::chrono::milliseconds;

// A connection's stream link with no writer: the test takes what was queued for it.
class mem_link : public cvc::relay_stream_link {
public:
  std::vector<relay_stream_frame> take() {
    std::vector<relay_stream_frame> out;
    while (queued_frames() > 0) {
      item it;
      if (!pop(it))
        break;
      out.push_back(std::move(it.frame));
      done(it);
    }
    return out;
  }

protected:
  void ensure_writer() override {}
};

// A 16-byte stream id, distinct for each N.
std::string stream_id(int n) {
  std::string id(cvc::kRelayStreamIdBytes, 'x');
  id[0] = static_cast<char>(n & 0xff);
  return id;
}

// What the host's hook was asked.
struct asked {
  std::uint64_t ticket = 0;
  relay_stream_request request;
  std::string meta;
};

// A table in room "r" whose admit hook lets any two pids but "Z" stream (the roster), with a link
// for each pid the test names, found by the table as a transport's finder finds them. Each pid's
// connection has the principal "u-<pid>".
struct table_fixture {
  explicit table_fixture(cvc::relay_stream_limits limits = cvc::relay_stream_limits())
      : table(limits) {
    table.add_finder(this, [this](const std::string &pid) -> cvc::relay_stream_link * {
      const auto it = links.find(pid);
      return it == links.end() ? nullptr : it->second.get();
    });
    table.set_admit([](const relay_stream_request &r, std::string &why) {
      if (r.room != "r" || r.from_pid == "Z" || r.to_pid == "Z") {
        why = "both ends must be joined";
        return relay_stream_code::refused;
      }
      return relay_stream_code::none;
    });
  }
  ~table_fixture() {
    for (auto &l : links)
      table.link_gone(*l.second);
  }

  // Record each question, leaving it unanswered, and each ticket the table gives up on.
  void ask_later() {
    table.set_host_admit(
        [this](std::uint64_t ticket, const relay_stream_request &r) {
          std::lock_guard<std::mutex> lk(mu);
          asked a;
          a.ticket = ticket;
          a.request = r;
          a.meta = r.meta ? *r.meta : std::string();
          a.request.meta = nullptr;
          questions.push_back(std::move(a));
        },
        [this](std::uint64_t ticket) {
          std::lock_guard<std::mutex> lk(mu);
          forgotten.push_back(ticket);
        });
  }
  std::vector<asked> asked_now() {
    std::lock_guard<std::mutex> lk(mu);
    return questions;
  }

  mem_link &link(const std::string &pid) {
    std::unique_ptr<mem_link> &l = links[pid];
    if (!l)
      l = std::make_unique<mem_link>();
    return *l;
  }
  void from(const std::string &pid, relay_stream_frame f) {
    table.on_frame(link(pid), pid, "u-" + pid, std::move(f));
  }
  std::vector<relay_stream_frame> take(const std::string &pid) { return link(pid).take(); }

  // A opens stream N to B, with META.
  void open(int n, const std::string &meta = std::string()) {
    from("A", cvc::relay_stream_open(stream_id(n), "r", "B", meta));
  }

  std::mutex mu;
  std::vector<asked> questions;
  std::vector<std::uint64_t> forgotten;
  std::map<std::string, std::unique_ptr<mem_link>> links;
  cvc::relay_streams table;
};

// The single frame of kind K in FRAMES, or nullptr.
const relay_stream_frame *only(const std::vector<relay_stream_frame> &frames, frame_kind k) {
  return frames.size() == 1 && frames[0].type == k ? &frames[0] : nullptr;
}

std::uint64_t credit_in(const std::vector<relay_stream_frame> &frames) {
  std::uint64_t n = 0;
  for (const relay_stream_frame &f : frames)
    if (f.type == frame_kind::credit)
      n += f.credit;
  return n;
}

} // namespace

// The host is asked about an open only once the admit hook (the roster) has let it through, with
// the opener's principal, both pids and the open's meta; the open waits, reaching no one, until it
// answers; a yes forwards it, and an answer to a ticket answered already does nothing.
TEST(RelayStreamsHostTest, HostIsAskedAfterTheRosterAndTheOpenWaits) {
  table_fixture T;
  T.ask_later();
  T.link("B");
  T.link("Z");

  T.from("A", cvc::relay_stream_open(stream_id(1), "r", "Z")); // the roster refuses it
  const auto refused = T.take("A");
  ASSERT_NE(only(refused, frame_kind::close), nullptr);
  EXPECT_EQ(refused[0].code, relay_stream_code::refused);
  EXPECT_TRUE(refused[0].by_relay);
  EXPECT_TRUE(T.asked_now().empty()) << "the host is not asked about what the roster refused";

  T.open(2, "offer meta");
  ASSERT_EQ(T.asked_now().size(), 1u);
  const asked a = T.asked_now()[0];
  EXPECT_EQ(a.request.room, "r");
  EXPECT_EQ(a.request.from_pid, "A");
  EXPECT_EQ(a.request.to_pid, "B");
  EXPECT_EQ(a.request.from_principal, "u-A");
  EXPECT_EQ(a.meta, "offer meta");
  EXPECT_TRUE(T.take("B").empty()) << "the open waits for the host";
  EXPECT_TRUE(T.take("A").empty());
  EXPECT_EQ(T.table.pending_count(), 1u);
  EXPECT_EQ(T.table.open_count(), 0u);

  ASSERT_TRUE(T.table.answer_admit(a.ticket, relay_stream_verdict()));
  const auto opened = T.take("B");
  ASSERT_NE(only(opened, frame_kind::open), nullptr);
  EXPECT_EQ(opened[0].stream_id, stream_id(2));
  EXPECT_EQ(opened[0].from_pid, "A");
  EXPECT_EQ(opened[0].meta, "offer meta");
  EXPECT_EQ(T.table.pending_count(), 0u);
  EXPECT_EQ(T.table.open_count(), 1u);
  EXPECT_EQ(T.table.total_opened(), 1u);
  EXPECT_FALSE(T.table.answer_admit(a.ticket, relay_stream_verdict())) << "answered already";
  EXPECT_TRUE(T.take("B").empty());
  EXPECT_TRUE(T.forgotten.empty()) << "an answered ticket is not given up on";
}

// The roster is asked again when the host says yes: an end that left the room while the open
// waited is refused as the roster refuses it.
TEST(RelayStreamsHostTest, RosterIsAskedAgainAfterTheWait) {
  table_fixture T;
  bool b_left = false;
  T.table.set_admit([&](const relay_stream_request &r, std::string &why) {
    if (b_left && r.to_pid == "B") {
      why = "both ends must be joined";
      return relay_stream_code::refused;
    }
    return relay_stream_code::none;
  });
  T.ask_later();
  T.link("B");
  T.open(1);
  ASSERT_EQ(T.asked_now().size(), 1u);
  b_left = true;
  EXPECT_TRUE(T.table.answer_admit(T.asked_now()[0].ticket, relay_stream_verdict()));
  const auto a = T.take("A");
  ASSERT_NE(only(a, frame_kind::close), nullptr);
  EXPECT_EQ(a[0].code, relay_stream_code::refused);
  EXPECT_EQ(a[0].reason, "both ends must be joined");
  EXPECT_TRUE(a[0].by_relay);
  EXPECT_TRUE(T.take("B").empty());
  EXPECT_EQ(T.table.total_opened(), 0u);
}

// The host's refusal answers the opener as the relay's (by_relay, so a client may send it once
// more), with the host's reason, or "not admitted"; a `limit` stays `limit`. The receiver hears of
// none of them.
TEST(RelayStreamsHostTest, HostsRefusalIsTheRelays) {
  table_fixture T;
  T.ask_later();
  T.link("B");
  T.open(1);
  T.open(2);
  T.open(3);
  const auto q = T.asked_now();
  ASSERT_EQ(q.size(), 3u);
  relay_stream_verdict no;
  no.code = relay_stream_code::refused;
  no.reason = "no such offer";
  ASSERT_TRUE(T.table.answer_admit(q[0].ticket, no));
  no.reason.clear();
  ASSERT_TRUE(T.table.answer_admit(q[1].ticket, no));
  no.code = relay_stream_code::limit;
  no.reason = "over this principal's share";
  ASSERT_TRUE(T.table.answer_admit(q[2].ticket, no));

  const auto a = T.take("A");
  ASSERT_EQ(a.size(), 3u);
  EXPECT_EQ(a[0].stream_id, stream_id(1));
  EXPECT_EQ(a[0].code, relay_stream_code::refused);
  EXPECT_EQ(a[0].reason, "no such offer");
  EXPECT_TRUE(a[0].by_relay);
  EXPECT_EQ(a[1].reason, "not admitted");
  EXPECT_TRUE(a[1].by_relay);
  EXPECT_EQ(a[2].code, relay_stream_code::limit);
  EXPECT_EQ(a[2].reason, "over this principal's share");
  EXPECT_TRUE(T.take("B").empty());
  EXPECT_EQ(T.table.total_refused(), 3u);
  EXPECT_EQ(T.table.total_opened(), 0u);
}

// The hook runs without the table's lock: it may answer at once, from inside, and read the table.
// One that throws refuses its open with what it threw. An answer may come from another thread.
TEST(RelayStreamsHostTest, HookAnswersFromInsideOrAnotherThread) {
  table_fixture T;
  T.link("B");
  std::size_t seen_open = 99;
  T.table.set_host_admit([&](std::uint64_t ticket, const relay_stream_request &r) {
    seen_open = T.table.open_count(); // takes the table's lock
    if (r.meta && *r.meta == "throw")
      throw std::runtime_error("the hook broke");
    T.table.answer_admit(ticket, relay_stream_verdict());
  });
  T.open(1);
  EXPECT_EQ(seen_open, 0u);
  EXPECT_NE(only(T.take("B"), frame_kind::open), nullptr);

  T.open(2, "throw");
  const auto a = T.take("A");
  ASSERT_NE(only(a, frame_kind::close), nullptr);
  EXPECT_EQ(a[0].code, relay_stream_code::refused);
  EXPECT_EQ(a[0].reason, "the hook broke");
  EXPECT_EQ(T.table.pending_count(), 0u);

  T.ask_later();
  T.open(3);
  const auto q = T.asked_now();
  ASSERT_EQ(q.size(), 1u);
  bool answered = false;
  std::thread([&] { answered = T.table.answer_admit(q[0].ticket, relay_stream_verdict()); }).join();
  EXPECT_TRUE(answered);
  EXPECT_NE(only(T.take("B"), frame_kind::open), nullptr);
}

// An open waiting on the host holds its id and its place among its opener's streams. Its opener's
// close takes it back, and so does its opener's connection going; either way the host's answer
// then does nothing, and the receiver never hears of it.
TEST(RelayStreamsHostTest, WaitingOpenEndsWithItsOpener) {
  cvc::relay_stream_limits lim;
  lim.streams_out = 2;
  table_fixture T(lim);
  T.ask_later();
  T.link("B");
  T.open(1);
  T.open(1); // the same id again
  auto a = T.take("A");
  ASSERT_NE(only(a, frame_kind::close), nullptr);
  EXPECT_EQ(a[0].code, relay_stream_code::error);
  EXPECT_EQ(a[0].reason, "the stream id is in use");
  T.open(2);
  T.open(3); // a third, past streams_out
  a = T.take("A");
  ASSERT_NE(only(a, frame_kind::close), nullptr);
  EXPECT_EQ(a[0].stream_id, stream_id(3));
  EXPECT_EQ(a[0].code, relay_stream_code::limit);
  EXPECT_EQ(T.table.pending_count(), 2u);

  T.from("A", cvc::relay_stream_close(stream_id(1), relay_stream_code::done));
  EXPECT_EQ(T.table.pending_count(), 1u);
  const auto q = T.asked_now();
  ASSERT_EQ(q.size(), 2u);
  EXPECT_EQ(T.forgotten, std::vector<std::uint64_t>{q[0].ticket}) << "the host is told";
  EXPECT_FALSE(T.table.answer_admit(q[0].ticket, relay_stream_verdict()));

  T.table.link_gone(T.link("A"));
  EXPECT_EQ(T.table.pending_count(), 0u);
  EXPECT_EQ(T.forgotten, (std::vector<std::uint64_t>{q[0].ticket, q[1].ticket}));
  EXPECT_FALSE(T.table.answer_admit(q[1].ticket, relay_stream_verdict()));
  EXPECT_TRUE(T.take("B").empty()) << "the receiver hears of no open that waited";
  EXPECT_EQ(T.table.total_opened(), 0u);
}

// An open the host has not answered within admit_timeout is refused by the sweep, and the host's
// late answer does nothing.
TEST(RelayStreamsHostTest, UnansweredOpenIsRefusedAfterTheTimeout) {
  cvc::relay_stream_limits lim;
  lim.admit_timeout = ms(50);
  table_fixture T(lim);
  T.ask_later();
  T.link("B");
  T.open(1);
  EXPECT_EQ(T.table.sweep(), 0u) << "not overdue yet";
  std::this_thread::sleep_for(ms(80));
  EXPECT_EQ(T.table.sweep(), 1u);
  const auto a = T.take("A");
  ASSERT_NE(only(a, frame_kind::close), nullptr);
  EXPECT_EQ(a[0].code, relay_stream_code::refused);
  EXPECT_EQ(a[0].reason, "the relay did not decide in 50 ms");
  EXPECT_TRUE(a[0].by_relay);
  ASSERT_EQ(T.asked_now().size(), 1u);
  EXPECT_EQ(T.forgotten, std::vector<std::uint64_t>{T.asked_now()[0].ticket})
      << "the host is told it need not answer";
  EXPECT_FALSE(T.table.answer_admit(T.asked_now()[0].ticket, relay_stream_verdict()));
  EXPECT_TRUE(T.take("B").empty());
}

// The host hears of each stream the table forwarded once, as it closes, with the data it carried
// and how it ended, outside the table's lock: done, a receiver's refusal, gone. Opens refused, or
// taken back while they waited, are no streams.
TEST(RelayStreamsHostTest, ClosedHookHearsEachStreamOnce) {
  table_fixture T;
  std::vector<relay_stream_closed> closed;
  std::size_t open_then = 99;
  T.table.set_on_closed([&](const relay_stream_closed &c) {
    open_then = T.table.open_count(); // takes the table's lock
    closed.push_back(c);
  });
  T.link("B");
  T.link("C");

  T.open(1);
  ASSERT_NE(only(T.take("B"), frame_kind::open), nullptr);
  T.from("B", cvc::relay_stream_credit(stream_id(1), 100));
  T.from("A", cvc::relay_stream_data(stream_id(1), 0, std::string(60, 'a')));
  T.from("A", cvc::relay_stream_data(stream_id(1), 1, std::string(40, 'b')));
  T.from("A", cvc::relay_stream_close(stream_id(1), relay_stream_code::done));
  ASSERT_EQ(closed.size(), 1u);
  EXPECT_EQ(closed[0].stream_id, stream_id(1));
  EXPECT_EQ(closed[0].room, "r");
  EXPECT_EQ(closed[0].from_pid, "A");
  EXPECT_EQ(closed[0].to_pid, "B");
  EXPECT_EQ(closed[0].bytes, 100u);
  EXPECT_EQ(closed[0].code, relay_stream_code::done);
  EXPECT_EQ(open_then, 0u);

  T.open(2);
  T.from("B", cvc::relay_stream_close(stream_id(2), relay_stream_code::refused, "not wanted"));
  ASSERT_EQ(closed.size(), 2u);
  EXPECT_EQ(closed[1].code, relay_stream_code::refused);
  EXPECT_EQ(closed[1].reason, "not wanted");
  EXPECT_EQ(closed[1].bytes, 0u);

  T.from("C", cvc::relay_stream_open(stream_id(3), "r", "B"));
  T.from("Z", cvc::relay_stream_open(stream_id(4), "r", "B")); // refused: no stream
  T.table.link_gone(T.link("B"));
  ASSERT_EQ(closed.size(), 3u);
  EXPECT_EQ(closed[2].stream_id, stream_id(3));
  EXPECT_EQ(closed[2].code, relay_stream_code::gone);

  T.link("D");
  T.ask_later();
  T.from("A", cvc::relay_stream_open(stream_id(5), "r", "D"));
  T.from("A", cvc::relay_stream_close(stream_id(5), relay_stream_code::done));
  EXPECT_EQ(closed.size(), 3u) << "an open taken back while it waited is no stream";
}

// A close's bytes are what reached the receiver's connection: data still queued for it when the
// stream ends any way but the opener's own close is dropped and not counted, and so is data that
// found its link closed. After the opener's `done` the queued data follows, and counts.
TEST(RelayStreamsHostTest, ClosedHookCountsWhatReachedTheReceiver) {
  table_fixture T;
  std::vector<relay_stream_closed> closed;
  T.table.set_on_closed([&](const relay_stream_closed &c) { closed.push_back(c); });
  T.link("B");

  T.open(1);
  T.from("B", cvc::relay_stream_credit(stream_id(1), 1000));
  T.from("A", cvc::relay_stream_data(stream_id(1), 0, std::string(300, 'a')));
  T.take("B"); // written: the open and the 300
  T.from("A", cvc::relay_stream_data(stream_id(1), 1, std::string(200, 'b'))); // still queued
  T.from("B", cvc::relay_stream_close(stream_id(1), relay_stream_code::error, "bad bytes"));
  ASSERT_EQ(closed.size(), 1u);
  EXPECT_EQ(closed[0].code, relay_stream_code::error);
  EXPECT_EQ(closed[0].bytes, 300u) << "the 200 still queued were dropped";

  T.open(2);
  T.from("B", cvc::relay_stream_credit(stream_id(2), 1000));
  T.from("A", cvc::relay_stream_data(stream_id(2), 0, std::string(100, 'c')));
  T.from("A", cvc::relay_stream_close(stream_id(2), relay_stream_code::done));
  ASSERT_EQ(closed.size(), 2u);
  EXPECT_EQ(closed[1].bytes, 100u) << "a done's queued data follows it";

  T.open(3);
  T.from("B", cvc::relay_stream_credit(stream_id(3), 1000));
  T.from("A", cvc::relay_stream_data(stream_id(3), 0, std::string(50, 'd')));
  T.take("B");
  T.link("B").close(); // its connection is ending: nothing more is queued for it
  T.from("A", cvc::relay_stream_data(stream_id(3), 1, std::string(70, 'e')));
  T.table.link_gone(T.link("B"));
  ASSERT_EQ(closed.size(), 3u);
  EXPECT_EQ(closed[2].code, relay_stream_code::gone);
  EXPECT_EQ(closed[2].bytes, 50u) << "data that found the link closed never reached it";
}

// The host's cap holds back the receiver's credit and passes it on to the opener no faster than the
// rate (a second's worth at once), so the opener can send no faster; the sweep passes on what has
// come due. Data within the credit the receiver granted but past what was passed on is `flow`.
TEST(RelayStreamsHostTest, CapPassesCreditOnAtTheRate) {
  constexpr std::uint64_t kRate = 1000;
  table_fixture T;
  T.table.set_host_admit([&](std::uint64_t ticket, const relay_stream_request &) {
    relay_stream_verdict yes;
    yes.rate = kRate;
    T.table.answer_admit(ticket, yes);
  });
  T.link("B");
  T.open(1);
  ASSERT_NE(only(T.take("B"), frame_kind::open), nullptr);

  const auto t0 = std::chrono::steady_clock::now();
  T.from("B", cvc::relay_stream_credit(stream_id(1), 10000));
  std::uint64_t passed = credit_in(T.take("A"));
  EXPECT_EQ(passed, kRate) << "a second's worth at once";
  auto r = T.table.reports();
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r[0].rate, kRate);
  EXPECT_EQ(r[0].held, 10000 - kRate);
  EXPECT_EQ(r[0].granted, 10000u);

  std::this_thread::sleep_for(ms(300));
  T.table.sweep();
  passed += credit_in(T.take("A"));
  const double elapsed =
      std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_GE(passed, kRate + 300 * kRate / 1000) << "the sweep passes on what came due";
  EXPECT_LE(static_cast<double>(passed), static_cast<double>(kRate) + elapsed * kRate + 1.0)
      << "no faster than the rate";
  r = T.table.reports();
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r[0].held, 10000 - passed);

  // The opener sends within what it was passed (after which the cap may pass on a little more),
  // then one chunk a byte past it.
  T.from("A", cvc::relay_stream_data(stream_id(1), 0, std::string(passed - 10, 'x')));
  EXPECT_EQ(T.table.open_count(), 1u);
  const std::uint64_t left = 10 + credit_in(T.take("A"));
  T.from("A", cvc::relay_stream_data(stream_id(1), 1, std::string(left + 1, 'y')));
  const auto a = T.take("A");
  ASSERT_NE(only(a, frame_kind::close), nullptr);
  EXPECT_EQ(a[0].code, relay_stream_code::flow);
  EXPECT_EQ(T.table.open_count(), 0u);
}

// A credit that carries the end-to-end handshake goes to the opener whole, cap or not: it is the
// room for the opener's first message. The cap counts it, so what follows waits.
TEST(RelayStreamsHostTest, CapPassesTheHandshakesCreditWhole) {
  table_fixture T;
  T.table.set_host_admit([&](std::uint64_t ticket, const relay_stream_request &) {
    relay_stream_verdict yes;
    yes.rate = 100;
    T.table.answer_admit(ticket, yes);
  });
  T.link("B");
  T.open(1);
  T.take("B");
  T.from("B", cvc::relay_stream_credit(stream_id(1), 4137, "hello"));
  auto a = T.take("A");
  ASSERT_NE(only(a, frame_kind::credit), nullptr);
  EXPECT_EQ(a[0].credit, 4137u);
  EXPECT_EQ(a[0].handshake, "hello");
  T.from("B", cvc::relay_stream_credit(stream_id(1), 1000));
  T.table.sweep();
  EXPECT_TRUE(T.take("A").empty()) << "the handshake's credit used up the bucket";
  const auto r = T.table.reports();
  ASSERT_EQ(r.size(), 1u);
  EXPECT_EQ(r[0].held, 1000u);
}

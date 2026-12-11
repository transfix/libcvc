/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef __CVC_STATE_RELAY_STREAMS_H__
#define __CVC_STATE_RELAY_STREAMS_H__

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/core/namespace.h>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace cvc {

// ----------------
// Relay byte streams (docs/roadmap/RELAY_STREAMS.md, X8a)
// ----------------
// A stream carries bytes one way, from the participant that opens it to one other participant of
// the same room, through the relay both are joined to. The receiver grants credit, and the relay
// forwards no more data than it granted, so a slow receiver slows its sender instead of growing a
// queue on the relay. The frames are StreamOpen, StreamCredit, StreamData and StreamClose of
// proto/state_transport.proto; a transport decodes them to relay_stream_frame.
//
//   relay_stream_frame  one frame, decoded.
//   relay_stream_link   the stream frames bound for one connection, in order, drained by that
//                       connection's own writer (a transport's), so stream bytes neither wait on
//                       nor hold up the connection's other writes, and are never skipped the way
//                       a backed-up connection's snapshots are.
//   relay_streams       the relay's table: it checks each frame a client sends against its stream
//                       and the limits, and queues it on the other end's link.
//
// The relay never looks inside the bytes or the open's meta (X9 encrypts both end to end).

// How a stream ended (StreamClose.code). `none` is not sent: it is admit's "yes".
enum class relay_stream_code : std::uint8_t {
  none = 0,
  done = 1,    // the opener sent everything (after its last data)
  refused = 2, // the receiver or the relay would not take it, or no first credit came in time
  flow = 3,    // data past the credit the receiver granted
  gone = 4,    // the other end's connection went
  limit = 5,   // a relay limit (relay_stream_limits)
  error = 6,   // anything else: a malformed or out-of-order frame
};
// "done", "refused", "flow", "gone", "limit", "error" ("" for none).
const char *relay_stream_code_name(relay_stream_code code) noexcept;

// The size of a stream id, and the most a StreamOpen's meta and a StreamClose's reason may hold
// (RELAY_STREAMS.md §1.2).
constexpr std::size_t kRelayStreamIdBytes = 16;
constexpr std::size_t kRelayStreamMetaMax = 4096;
constexpr std::size_t kRelayStreamReasonMax = 200;

// One stream frame. Only the fields of its kind are on the wire.
struct relay_stream_frame {
  enum class kind : std::uint8_t { open, credit, data, close };
  kind type = kind::open;
  std::string stream_id; // kRelayStreamIdBytes random bytes, the opener's
  // open
  std::string room;
  std::string to_pid;
  std::string from_pid;        // the relay sets it; an opener's value is ignored
  std::string meta;            // the application's, at most kRelayStreamMetaMax bytes
  std::uint32_t max_chunk = 0; // 0: the relay's chunk limit
  // credit: how many more bytes the receiver will take, and with the first, the receiver's half of
  // the end-to-end handshake (X9; at most kRelayStreamMetaMax bytes, opaque to the relay)
  std::uint64_t credit = 0;
  std::string handshake;
  // data
  std::uint64_t seq = 0; // from 0, one more each frame
  std::string bytes;
  // close
  relay_stream_code code = relay_stream_code::none;
  std::string reason;    // at most kRelayStreamReasonMax bytes
  bool by_relay = false; // the relay refused the open as it came (an end's value is ignored)
};

relay_stream_frame relay_stream_open(std::string stream_id, std::string room, std::string to_pid,
                                     std::string meta = std::string(), std::uint32_t max_chunk = 0);
relay_stream_frame relay_stream_credit(std::string stream_id, std::uint64_t bytes,
                                       std::string handshake = std::string());
relay_stream_frame relay_stream_data(std::string stream_id, std::uint64_t seq, std::string bytes);
relay_stream_frame relay_stream_close(std::string stream_id, relay_stream_code code,
                                      std::string reason = std::string());

// The relay's limits (RELAY_STREAMS.md §1.5; arisrv's --stream-* flags). A frame past one closes
// its stream with `limit`; an open past one is answered `limit`.
struct relay_stream_limits {
  std::size_t streams_out = 8;                     // streams one connection has open, as opener
  std::size_t streams_in = 8;                      // streams open to one connection
  std::uint64_t window_max = 4ull << 20;           // the credit a stream may have outstanding
  std::uint64_t queue_max = 16ull << 20;           // stream bytes queued for one connection
  std::uint32_t opens_per_minute = 60;             // opens one connection may make a minute
  std::uint32_t chunk_max = 256u << 10;            // the largest data a frame may carry
  std::chrono::milliseconds credit_timeout{30000}; // an open with no first credit after this:
                                                   // `refused`
  std::chrono::milliseconds admit_timeout{5000};   // an open the host's hook has not answered
                                                   // after this: `refused`
};

// What one stream holds queued on its receiver's link: payload bytes now, and the most at once.
// Shared by the relay's table and the queued frames: a frame's bytes count until the writer takes
// it (or it is dropped).
struct relay_stream_meter {
  std::atomic<std::uint64_t> queued{0};
  std::atomic<std::uint64_t> peak{0};
};

// ----------------
// cvc::relay_stream_link
// ----------------
// The stream frames bound for one connection, owned by that connection. Anyone pushes; the
// connection's writer pops one, writes it, and calls done() with it, so a frame being written
// still counts against the queue (queued_bytes), though no longer on its stream's meter. A
// transport implements ensure_writer(), which starts its writer once. Thread-safe.
class relay_stream_link {
public:
  struct item {
    relay_stream_frame frame;
    std::uint64_t cost = 0;    // what it counts against the queue
    std::uint64_t payload = 0; // its data bytes, counted on `meter`
    std::shared_ptr<relay_stream_meter> meter;
  };

  relay_stream_link();
  virtual ~relay_stream_link();
  relay_stream_link(const relay_stream_link &) = delete;
  relay_stream_link &operator=(const relay_stream_link &) = delete;

  // Queue `it` behind what is queued (false, and nothing queued, once closed), then start the
  // writer if it has not started.
  bool push(item it);
  // The writer's: the next item, waiting for one; false once the link is closed.
  bool pop(item &out);
  // The writer is through with `it` (written or not): its bytes leave the queue.
  void done(const item &it);
  // Bytes queued now (each item's cost), the one being written included.
  std::uint64_t queued_bytes() const;
  std::size_t queued_frames() const;
  // Drop the queued items counted on `meter` (one stream's data); their bytes leave the queue.
  // Returns their payload: the stream's data that will not be written.
  std::uint64_t drop(const std::shared_ptr<relay_stream_meter> &meter);
  // Drop the queue and take nothing more; pop() returns false from now on.
  void close();
  bool closed() const;

  // An item's cost: its payload plus what a queued frame takes besides, so a flood of tiny
  // frames is counted too.
  static std::uint64_t cost_of(const relay_stream_frame &f);

protected:
  // Start this link's writer if it is not running. Called after each push, without the link's
  // lock (relay_streams calls push under its own).
  virtual void ensure_writer() = 0;

private:
  struct queue; // the deque and its lock, in the .cpp (kept out of the DLL's exports)
  std::unique_ptr<queue> _q;
};

// What the relay's admit hooks are asked about an open. `from_principal` is the opener's
// connection's principal ("" without an authenticator).
struct relay_stream_request {
  std::string room;
  std::string from_pid;
  std::string to_pid;
  std::string from_principal;
  const std::string *meta = nullptr;
};
// relay_stream_code::none admits the open; `refused` or `limit` answers the opener with it, and
// `reason`.
using relay_stream_admit =
    std::function<relay_stream_code(const relay_stream_request &request, std::string &reason)>;

// The host's answer about an open (RELAY_STREAMS.md §3: arisrvx's @stream_admit).
struct relay_stream_verdict {
  relay_stream_code code = relay_stream_code::none; // none admits; `refused` or `limit` does not
  std::string reason;                               // a refusal's
  std::uint64_t rate = 0; // an admitted stream's cap, in data bytes a second (0: none)
};
// The host's hook. The table asks it about each open its admit hook let through, after that
// check, without the table's lock, on the thread that handed the table the open. The host
// answers once, then or later and from any thread, with relay_streams::answer_admit(ticket, ...).
// Until it does the open waits: its id is taken and it counts among its opener's streams. One
// unanswered after limits.admit_timeout is refused. A yes forwards it only if the admit hook
// still lets it through.
using relay_stream_host_admit =
    std::function<void(std::uint64_t ticket, const relay_stream_request &request)>;
// Told, without the lock, of each ticket the table gave up on unanswered (the open ran out of
// time, or its opener closed it or went), so the host can let go of what waits for its answer.
using relay_stream_host_forget = std::function<void(std::uint64_t ticket)>;

// A stream that closed, as the table tells its host (arisrvx's @stream_closed). Each stream
// the table forwarded closes once; an open it refused or that waited on the host is no stream.
struct relay_stream_closed {
  std::string stream_id;
  std::string room;
  std::string from_pid;
  std::string to_pid;
  // The data the relay passed on to the receiver: what the opener sent, less what was still
  // queued for the receiver when the stream closed any way but the opener's own close (which its
  // data follows), and so dropped.
  std::uint64_t bytes = 0;
  relay_stream_code code = relay_stream_code::none;
  std::string reason;
  double age_s = 0.0;
};
// Called without the table's lock, on the thread that closed the stream. It must not block.
using relay_stream_on_closed = std::function<void(const relay_stream_closed &closed)>;

// One open stream, as the relay sees it.
struct relay_stream_report {
  std::string stream_id;
  std::string room;
  std::string from_pid;
  std::string to_pid;
  std::uint64_t granted = 0;     // credit the receiver granted, in all
  std::uint64_t sent = 0;        // data the opener sent
  std::uint64_t queued = 0;      // data queued for the receiver now
  std::uint64_t queued_peak = 0; // the most queued at once
  std::uint64_t rate = 0;        // the host's cap, data bytes a second (0: none)
  std::uint64_t held = 0;        // granted credit the cap holds back from the opener now
  bool credited = false;         // the receiver's first credit came
  double age_s = 0.0;
};

// ----------------
// cvc::relay_streams
// ----------------
// A relay's stream table, shared by its transports (each one finds the connection holding a pid
// among its own, so a stream may cross from one transport to another). A transport hands it each
// stream frame an accepted connection sends, with the pid that connection holds, and calls
// link_gone() when the connection ends. The table:
//   - forwards an open to the link of the connection holding `to_pid`, with `from_pid` set to the
//     opener's, when the admit hook says both are joined in `room`, the host's hook (if any)
//     admits it, the receiver's link is live, and the opener is within its limits; otherwise it
//     answers the opener `refused` or `limit`;
//   - holds back the credit of a stream the host capped (relay_stream_verdict::rate), passing it
//     on to the opener no faster than the cap (a credit that carries the X9 handshake goes
//     whole), so the opener sends no faster;
//   - forwards credit from the receiver to the opener, and data from the opener to the receiver,
//     checking that the data stays within the credit (`flow`) and in order (`error`), and that
//     the credit outstanding stays within window_max (`limit`);
//   - closes a stream with no first credit after credit_timeout (`refused`; sweep());
//   - closes every stream of a connection whose link holds more than queue_max (`limit`): that
//     connection is not reading, but its connection stays;
//   - closes a connection's streams when it goes, and sends the other end `gone`.
// A close from the opener follows its data to the receiver; any other close drops the data still
// queued for the receiver. A stream id is unique among the streams of both its ends, so a client
// names a stream by its id alone. Thread-safe: one lock over the table, never held across a write
// or a call of the host's hooks (set_host_admit, set_on_closed).
class relay_streams {
public:
  explicit relay_streams(relay_stream_limits limits = relay_stream_limits());
  ~relay_streams();
  relay_streams(const relay_streams &) = delete;
  relay_streams &operator=(const relay_streams &) = delete;

  relay_stream_limits limits() const;
  void set_limits(const relay_stream_limits &limits);
  // Who may open a stream to whom (arisrv: both joined in its room). Unset admits any two pids
  // whose connections the transports find. Called under the table's lock.
  void set_admit(relay_stream_admit admit);
  // The host's say on each open that admit let through (arisrvx: its program's @stream_admit),
  // and what it is told of the tickets the table gave up on (FORGET may be unset). Unset, admit's
  // yes is enough.
  void set_host_admit(relay_stream_host_admit hook, relay_stream_host_forget forget = nullptr);
  // The host's answer to the open `ticket` named. False when no open waits on it: answered, out of
  // time, or closed or gone with its opener.
  bool answer_admit(std::uint64_t ticket, const relay_stream_verdict &verdict);
  // Told of each stream as it closes (arisrvx: its program's @stream_closed).
  void set_on_closed(relay_stream_on_closed on_closed);

  // A transport's way to find the live link of the connection holding `pid` (nullptr when none
  // does). Called under the table's lock: it must not call back into the table.
  using link_finder = std::function<relay_stream_link *(const std::string &pid)>;
  void add_finder(const void *owner, link_finder finder);
  void remove_finder(const void *owner);

  // A stream frame from the connection whose link is `link`, which holds `pid` ("" when it holds
  // none: its opens are refused) and was admitted as `principal`.
  void on_frame(relay_stream_link &link, const std::string &pid, const std::string &principal,
                relay_stream_frame &&frame);
  // The connection of `link` went: its streams close, and their other ends are sent `gone`. The
  // table never touches `link` again.
  void link_gone(relay_stream_link &link);
  // Close each stream whose first credit is overdue, refuse each open whose host's answer is
  // overdue, and pass on the credit capped streams may have now. Returns how many it closed or
  // refused. Call it periodically (a transport's probe thread does, every 50 ms).
  std::size_t sweep();

  std::vector<relay_stream_report> reports() const;
  std::size_t open_count() const;
  std::size_t pending_count() const; // opens waiting on the host's hook
  std::uint64_t total_opened() const noexcept { return _opened.load(); }
  std::uint64_t total_refused() const noexcept { return _refused.load(); } // opens answered
  // Streams that closed with `code` (each stream once, by whatever closed it first).
  std::uint64_t total_closed(relay_stream_code code) const noexcept;
  std::uint64_t total_bytes() const noexcept { return _bytes.load(); } // data forwarded
  // The most data any one stream has had queued at once, over every stream so far.
  std::uint64_t peak_stream_queued() const noexcept { return _peak_queued.load(); }

private:
  struct impl;
  std::unique_ptr<impl> _impl;
  std::atomic<std::uint64_t> _opened{0}, _refused{0}, _bytes{0}, _peak_queued{0};
  std::atomic<std::uint64_t> _closed[7] = {};
};

} // namespace cvc

#endif // __CVC_STATE_RELAY_STREAMS_H__

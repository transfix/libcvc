/**
 * @file stdio_pump.h
 * @brief The scheduler-thread core of a host's stdio edge (IO-2, docs/roadmap/ARIADNE_STDIO.md
 *        5.4, 6.4): what `cvc exec` and pycvc's Exec.run share.
 *
 * A host that gives its programs stdio makes a stdio_pump over its scheduler with three keys it
 * owns, sets binding() on the execute_options of the processes it starts, and calls the pump on
 * the scheduler's thread between slices:
 *
 * - **stdin.** The host holds the input it has read (lines, or chunks of at most 64 KiB) and
 *   hands it over with feed(), which delivers from the front while stdin has room and never into
 *   a full key: a host's post to a full channel would be dropped (IO-1), so what does not fit
 *   stays held. At the input's end, end_stdin() once nothing is held: receivers drain what is
 *   queued, then read-line gives nil.
 * - **stdout and stderr.** drain() pops what the programs sent, up to a byte bound the caller
 *   sets from its writer's room, so a slow consumer leaves stdout full and its writer parks
 *   (back-pressure). Each pop makes room for a parked sender. When the consumer has gone (EPIPE),
 *   close_out(gone): a print then raises RuntimeError (IO-Q2 (a)).
 * - **release()** forgets the keys' state and their queues (pycvc's keys are per run).
 *
 * The keys' policies are declared by the programs' first use of each name (stdio_binding.h),
 * not here: a program that never touches stdio keeps IO-1's undeclared path (R8). stdin_used()
 * says whether a program has touched stdin, so an edge can start its OS reader only then, and
 * never read input a program didn't ask for.
 *
 * Scheduler-thread only, as its scheduler. The OS half (reader and writer threads) is the
 * host's.
 */
#ifndef CVC_STATE_EXEC_STDIO_PUMP_H
#define CVC_STATE_EXEC_STDIO_PUMP_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/channel_flow.h>
#include <cvc/state/state_exec/stdio_binding.h>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc::state_exec {

class scheduler_base;
struct process_info;

/// Design 6.4's policy for a key an edge owns: stdin and stdout `wait`, stderr `drop`, each
/// 64 KiB of payload bytes.
channel_flow_policy default_stdio_policy(stdio_name n) noexcept;

/// The bytes a stdio message carries: a string's or bytes' own, and any other value as it prints
/// (to_string); a msg-send envelope's (a dict with a `payload`) its payload's.
std::string stdio_payload(const value_t &msg);

/// Whose stdin, stdout or stderr the scheduler key `key` is, as resolve_channel_key makes it: its
/// document's root, "" for the app root's own. None for any other key.
std::optional<std::string_view> stdio_key_root(std::string_view key) noexcept;

/// The scope a stdio message was sent from: its sender's root path ("" for a program with no
/// root), which the runtime adds to the envelope of a send on a bound stdio name, or on any
/// channel with a policy (5.3 item 4). Nothing a program sends can set it: a program's data is
/// the envelope's payload. None when the message has none (a host's post, or a send on a key
/// with no policy), which an edge treats as another document's, never the outermost's.
std::optional<std::string> stdio_scope(const value_t &msg);

/// `msg`, a stdio message, as if it had been sent on `key`: its sender, type and payload as they
/// are.
value_t stdio_sent_on(const value_t &msg, const std::string &key);

/// A stdin message as an edge posts it: the envelope a msg-send makes ({status "delivered" path
/// content_type payload}), text/plain for a string, application/octet-stream for bytes.
value_t stdin_envelope(const std::string &key, value_t payload);

class stdio_pump {
public:
  struct keys_t {
    std::string in, out, err;
  };

  /// A pump over `sched` with the host's three keys. An empty `in` is a host with no stdin to
  /// give (under a full-screen UI, a relay's document): the binding's stdin is a null slot, so
  /// read-line gives nil at once, and feed, end_stdin and stdin_used do nothing.
  stdio_pump(scheduler_base &sched, keys_t keys);

  /// The binding for the processes the host starts: a host-owned channel slot on each key.
  const stdio_ptr &binding() const noexcept { return binding_; }
  const keys_t &keys() const noexcept { return keys_; }
  const std::string &key(stdio_name n) const noexcept {
    return n == stdio_name::in ? keys_.in : n == stdio_name::out ? keys_.out : keys_.err;
  }

  /// Whether a program has used stdin (read-line, or a msg verb on "stdin"), or a process waits
  /// on its key now. A first use through a copy of the binding (a child whose binding spawn-opts
  /// rebuilt) counts too: any first use declares 6.4's policy on the key.
  bool stdin_used() const;

  /// Whether `p` waits for something this pump's edge brings, which always comes or ends the
  /// wait: input on stdin (it receives on the stdin key, "msg <key>": a message, or the input's
  /// end), or room on stdout or stderr (a sender parked on the full key, "send <key>": the
  /// writer's room, or its consumer gone). A host that ends a run once nothing can wake what is
  /// left (run_with_stdio's may_end, cvc exec's) counts only these as wakeable. A wait on any
  /// other channel, a stdin a process rebound to a channel of its own included, is not one.
  bool waits_on_edge(const process_info &p) const;

  /// Deliver held stdin messages (strings, bytes, or envelopes) from the front of `held` while
  /// stdin takes them: open, with room, or a receiver waiting. Stops at the first that does not
  /// fit, and drops everything once stdin is closed (a program closed it). The messages moved.
  std::size_t feed(std::deque<value_t> &held);

  /// Close stdin with `code` (done at the input's end): receivers drain what is queued, then
  /// read-line gives nil after done and raises after any other code. True when it was open.
  bool end_stdin(const std::string &code = "done", const std::string &reason = std::string());

  /// Pop what waits on `n`'s key (stdout or stderr), oldest first, until the payload bytes taken
  /// reach `max_bytes` (at least one message is taken when any waits). Each pop admits a parked
  /// sender.
  std::vector<value_t> drain(stdio_name n, std::size_t max_bytes);

  /// Whether anything waits on `n`'s key.
  bool pending(stdio_name n) const;

  /// Close `n`'s key (stdout or stderr) with `code` (gone, when the consumer has left): a print
  /// parked there and every later one raises RuntimeError with the code. True when it was open.
  bool close_out(stdio_name n, const std::string &code, const std::string &reason = std::string());

  /// Forget the three keys: their state and their queues. False for a key a process still waits
  /// on (it stays).
  bool release();

  /// Messages and payload bytes dropped from stdout and stderr: a drop policy's, and what was
  /// queued when the consumer left.
  std::uint64_t lost_messages() const noexcept { return lost_messages_; }
  /// Count what the host could not write.
  void note_lost(std::size_t messages) noexcept { lost_messages_ += messages; }

private:
  scheduler_base &sched_;
  keys_t keys_;
  stdio_ptr binding_;
  std::uint64_t lost_messages_ = 0;
};

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STDIO_PUMP_H

/**
 * @file channel_flow.h
 * @brief A message channel's end, capacity and full policy (IO-1, docs/roadmap/ARIADNE_STDIO.md
 *        5.3 and 6.1).
 *
 * Each of these is opt-in per channel. A channel that has none keeps today's path exactly (R8):
 * a message wakes every process parked on its key, else waits on the key, at most
 * max_pending_messages (1024), and one past that is dropped and counted in the scheduler's
 * pending_dropped. A scheduler keeps no state for such a key, and its only cost is the check that
 * it keeps none for any key (detail::channel_table::empty()).
 *
 * A key gains state when a policy is declared for it (scheduler_base::declare_channel: a
 * document's `channels:` entry with capacity: or full:, or a host's) or when it is closed
 * (msg-close). Then:
 *
 * - **An end.** (msg-close ch [code [reason]]) with room-stream-close's codes. Receivers drain
 *   what is queued; after a `done` close msg-recv gives nil, after any other code it raises
 *   RuntimeError with `code` and `reason` ("the stream ended" when the close gave none, as
 *   room-stream-read's). A close wakes every process parked on the key, those of other groups
 *   that subscribed at its home included (a deliver marked `ended`, route_entry), and a send to
 *   a closed channel returns {status "error" path reason "closed"}.
 * - **A capacity and a full policy.** Capacity counts messages, or payload bytes. When a send
 *   finds no receiver waiting and no room: `drop` drops it and counts it (today's rule, with this
 *   channel's cap and count); `refuse` returns {status "error" path reason "full"}; `wait` parks
 *   the sender, FIFO, until a receive makes room or the channel closes. A queue that is empty
 *   always takes one message, so a message larger than a byte capacity still passes, alone.
 * - **(msg-stats ch)**: the queue, the policy, the counts and the end.
 *
 * A parked sender waits as a receiver on send_wait_key(key), in its msg-send's await_call frame,
 * so the schedulers' receiver index, timers and has_runnable() serve it unchanged; (ps) and the
 * published rows show it waiting on "send <channel>". No program may name such a key (msg-* raise
 * ValueError). Every pop of the key's queue makes room, a remote receive's at the home included.
 * With a time limit (max_time) it waits at most what is left of it, and then its process ends as
 * the cap ends one, killed with time_limit_exceeded (wait_time_limit_exceeded, which no try
 * catches): the action lane's cap still bounds a writer that nobody reads (6.1, S6).
 *
 * A parked send publishes on the state bus (state::sendMessage) only once its message is admitted
 * (send_admit_fn), so a bus subscriber never sees a message a close, a kill or the time limit
 * drops.
 *
 * Only a program's msg-send is refused or parked. A host's post (post_message) and a send from
 * another group (Stage 2's routed send) can be answered by no one, so on a full channel they are
 * dropped and counted whatever the policy, and on a closed one dropped. A key homed in another
 * group keeps its state at its home: there msg-close is refused, and msg-stats gives only the count
 * its home published. A document's policies are declared at its home when it loads, and a key's
 * state lasts until its document's load or unload releases it (scheduler_base::release_channels).
 * Its own state there is not carried by a snapshot yet (the codec part of IO-1), so a family whose
 * keys have state, or with a member parked as a sender or waiting on such a key, is refused by
 * can_snapshot and snapshot(pid) and by the coordinator's migrate.
 */
#ifndef CVC_STATE_EXEC_CHANNEL_FLOW_H
#define CVC_STATE_EXEC_CHANNEL_FLOW_H

#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/types.h>
#include <deque>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cvc::state_exec {

/// What a parked send does once its message is admitted (IO-1): its state-bus send, which fills
/// in the envelope's and the reply's `status` and `path` (the state bus's answer). It runs in the
/// scheduler that admits it, at the key's home, and never throws. Empty: nothing to do.
using send_admit_fn = std::function<void(value_t &msg, value_t &reply)>;

/// What a channel with a policy does with a send it has no room for.
enum class channel_full : std::uint8_t { drop, refuse, wait };

/// A channel's capacity and full policy.
struct channel_flow_policy {
  /// Messages, or payload bytes when `bytes`.
  std::size_t capacity = 1024;
  bool bytes = false;
  channel_full full = channel_full::drop;
  /// IO-1b, a tee (ARIADNE_STDIO.md 5.5.1): the keys that each get a copy of every message this
  /// channel takes, at most kMaxChannelCopies, none of them this key or a '#' key. A copy is one
  /// hop: it lands in its target's queue and is not copied on from there.
  std::vector<std::string> copies;
  friend bool operator==(const channel_flow_policy &, const channel_flow_policy &) = default;
};

/// The largest capacity a policy may declare: 1,048,576 messages, or 1 GiB.
inline constexpr std::size_t kMaxChannelMessages = std::size_t{1} << 20;
inline constexpr std::size_t kMaxChannelBytes = std::size_t{1} << 30;
/// The most copies a policy may declare (IO-1b).
inline constexpr std::size_t kMaxChannelCopies = 8;

/// "drop", "refuse" or "wait".
const char *to_string(channel_full f) noexcept;
/// The policy `s` names, or nullopt.
std::optional<channel_full> parse_channel_full(std::string_view s) noexcept;
/// A capacity as `channels:` writes it: a whole number of messages (`256`), or of bytes with a
/// unit, B, KiB, MiB or GiB (`64KiB`). False, with `error` saying why, for anything else, zero,
/// or more than kMaxChannelMessages messages or kMaxChannelBytes bytes.
bool parse_channel_capacity(std::string_view s, std::size_t &capacity, bool &bytes,
                            std::string &error);

/// Whether `code` is one of msg-close's codes, room-stream-close's: done, refused, flow, gone,
/// limit, error.
bool is_channel_close_code(std::string_view code) noexcept;

/// How a channel ended (msg-close).
struct channel_end {
  std::string code;
  std::string reason;
  /// It was closed again since, which changes nothing else: a program's msg-close of a stdin whose
  /// input had ended, say.
  bool again = false;
};

/// The exception a receive on a channel closed with a code other than done raises once it has
/// drained: RuntimeError "<verb>: <code>: <reason>" (or "<verb>: <code>" with no reason), with the
/// fields `code` and `reason`, the shape room-stream's raise has.
value_t channel_closed_error(const char *verb, const channel_end &end);

/// What a print (or eprint) raises when its stdout (stderr), `key`, is full and refuses more
/// (IO-2): at the call, or once parked behind a tee copy's room (IO-1b) if the key filled
/// meanwhile.
value_t stdio_refused_error(const char *verb, const std::string &key);

/// What a program's send on a key comes to (scheduler_base::check_send).
enum class send_gate : std::uint8_t {
  open,   ///< send it as today (a receiver waits, it fits, or `drop`: the delivery counts it)
  closed, ///< the channel is closed: {status "error" reason "closed"}
  full,   ///< `refuse` and no room: {status "error" reason "full"} (counted)
  park    ///< `wait` and no room, or senders parked before it: the sender parks
};

/// (msg-stats ch): scheduler_base::get_channel_stats.
struct channel_stats {
  /// The key has state here (a policy, or a close). Without it only `queued` and `bytes` are
  /// read, and `policy` is the undeclared rule (max_pending_messages, drop).
  bool state = false;
  /// Its home is another group's: only `queued` is known, as that home last published it.
  bool remote = false;
  bool declared = false; ///< a policy was declared for it
  channel_flow_policy policy;
  std::size_t queued = 0;  ///< messages waiting
  std::size_t bytes = 0;   ///< their payload bytes (detail::message_bytes)
  std::size_t senders = 0; ///< senders parked now
  /// Processes waiting to receive on it now (IO-2: an edge reads stdin once one waits). Any
  /// key, state or not; another group's subscribers at this home included.
  std::size_t receivers = 0;
  std::uint64_t sent = 0;    ///< sends taken (delivered to a waiter, or queued) since it had state
  std::uint64_t dropped = 0; ///< dropped for want of room, or sent to it closed by a host
  std::uint64_t refused = 0; ///< refused `full`
  std::uint64_t waited = 0;  ///< sends that parked
  bool closed = false;
  channel_end end; ///< when closed
};

namespace detail {

/// A message's payload bytes, which a byte capacity counts: a string's or bytes' length, any other
/// data value's CBOR length (what msg-send puts on the state bus for it); a msg-send envelope's (a
/// dict with a `payload`) its payload's. A dict with no `payload`, and a value with no CBOR, 0.
std::size_t message_bytes(const value_t &msg) noexcept;

/// The end a print parked on a key raises with when the key's state is released under it
/// (release_channels): gone, "the channel was released". Made at each call: no process-wide
/// state (tools/singleton_scan).
channel_end released_end();

/// Why a policy for `key` may not have `copies` (IO-1b): more than kMaxChannelCopies, an empty
/// key, a '#' key, `key` itself, or one named twice. "" when it may.
std::string copies_refusal(const std::string &key, std::span<const std::string> copies);

/// A copy of a message's lists and dicts, keeping their sharing and cycles; everything else shared
/// (td B9, B12). Each group a message reaches gets its own envelope, and so does each copy a tee
/// makes (IO-1b). Defined in exec_router.cpp.
value_t copy_envelope(const value_t &v);

/// The key a sender parked on `key` waits on as a receiver: `key` + "#send".
std::string send_wait_key(const std::string &key);
/// Whether `key` is such a key (ends in "#send"): the scheduler's, which no program may name.
bool is_send_wait_key(std::string_view key) noexcept;

/// A scheduler's IO-1 state, by channel key: only keys with a policy or an end have an entry.
/// Scheduler-thread only, like its scheduler.
class channel_table {
public:
  /// A sender parked on a full `wait` channel: the envelope it sends, the dict its msg-send
  /// returns once it is taken (its status and path), and the envelope's payload bytes.
  struct parked {
    int pid = -1;
    value_t msg;
    value_t reply;
    std::size_t bytes = 0;
    send_admit_fn admit; ///< run when `msg` is admitted, before it is queued
    /// When it parked, in this table's order (park): IO-1b admits the oldest first across a
    /// key's FIFO and those of the primaries that copy into the key.
    std::uint64_t seq = 0;
  };
  struct entry {
    std::optional<channel_flow_policy> policy;
    bool closed = false;
    channel_end end;
    std::size_t bytes = 0; ///< payload bytes queued on the key
    std::uint64_t sent = 0, dropped = 0, refused = 0, waited = 0;
    std::deque<parked> senders; ///< FIFO
    /// IO-1b: the keys whose policies copy into this one. A pop or a close here admits their
    /// parked senders too, which may have waited for room here (a `wait` copy).
    std::vector<std::string> pacing;
  };

  bool empty() const noexcept { return map_.empty(); }
  entry *find(const std::string &key) noexcept {
    const auto it = map_.find(key);
    return it == map_.end() ? nullptr : &it->second;
  }
  const entry *find(const std::string &key) const noexcept {
    const auto it = map_.find(key);
    return it == map_.end() ? nullptr : &it->second;
  }
  /// The key's entry, made empty when it has none.
  entry &get(const std::string &key) { return map_[key]; }
  /// Forget `key`'s entry (IO-2: an edge's key released). Its parked senders are the caller's.
  void erase(const std::string &key) { map_.erase(key); }

  /// Whether a message of `bytes` fits a queue of `count` messages under `e`'s policy (one with
  /// none fits: its rule is the scheduler's). An empty queue takes any one message.
  static bool fits(const entry &e, std::size_t count, std::size_t bytes) noexcept;

  /// The key `pid` is parked as a sender on, or null.
  const std::string *parked_on(int pid) const noexcept {
    const auto it = parked_.find(pid);
    return it == parked_.end() ? nullptr : &it->second;
  }
  /// Park `p` on `key`, at the tail. A park of the same pid left from before (a wait that timed
  /// out, or that something else ended) is dropped first.
  void park(const std::string &key, parked p);
  /// Forget that `pid` is parked (its entry's FIFO is the caller's to pop).
  void forget(int pid) { parked_.erase(pid); }

  /// Whether a key equal to `root`, or under it (`root` + '.' + more), has an entry; any key
  /// when `root` is empty.
  bool any_under(const std::string &root) const;
  bool any_under(std::span<const std::string> roots) const;

  /// Take out every entry whose key starts with `prefix` (a document's `<root>.channels.`), with
  /// their keys: a document's channels at its load or unload. Their parked senders stay known
  /// (parked_on) for the caller to wake or forget. A primary taken out no longer copies into its
  /// copies (copiers_of).
  std::vector<std::pair<std::string, entry>> take_under(const std::string &prefix);

  /// IO-1b: record that `primary`'s declared policy copies into `copy`, once, wherever `copy` is
  /// homed. A copy's entry made later (its state released and made again, or its key homed here
  /// since) takes these as its `pacing`, without a walk over every entry.
  void note_copier(const std::string &copy, const std::string &primary);
  /// The primaries recorded as copying into `copy`, in the order they were noted, or null.
  const std::vector<std::string> *copiers_of(const std::string &copy) const noexcept;

  const std::unordered_map<std::string, entry> &all() const noexcept { return map_; }

private:
  std::unordered_map<std::string, entry> map_;
  std::unordered_map<int, std::string> parked_; // pid -> key
  std::uint64_t park_seq_ = 0;
  /// IO-1b: copy key -> the primaries whose declared policies copy into it (note_copier).
  std::unordered_map<std::string, std::vector<std::string>> copiers_;
};

} // namespace detail
} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_CHANNEL_FLOW_H

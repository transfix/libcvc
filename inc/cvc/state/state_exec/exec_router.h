/**
 * @file exec_router.h
 * @brief Stage 2's router and pid directory (docs/STATE_EXEC_THREADED.md 4.5, 4.6; S2.md S2b): the
 * group each channel key is homed at, the group each pid is in, and the handle a group is posted
 * to by. One of each per app (app::exec_router()), beside its pid source.
 *
 * The rules S2b.0 freezes (S2.md S2-Q7..S2-Q10; change them only through the lead), as amended from
 * the router model's findings (tools/locks_model/router.py; S2b.0a) and the R2 reviews (S2b.R2):
 *
 * - **Homes.** A resolved channel key's home is the group that registered the longest prefix
 *   covering it (the key itself, or the prefix followed by '.'), else group 0, the app scheduler,
 *   which registers "" when app::exec_scheduler() builds it (a key homed at an unbuilt group 0
 *   builds it). A '#' key is never routed: it stays in the group that resolves it. Registering a
 *   prefix moves no waiter or message already parked on a key under it.
 * - **Islands.** A group that registered no prefix (a Stage 1 host's own group: has_prefix() is
 *   false) keeps every key no other group's prefix covers in its own scheduler, router on or off,
 *   as today; only a key under another group's prefix is routed from it. So a plain group's own
 *   messaging never changes home as the router turns on and off. Two plain groups exchange messages
 *   only on keys a group with a prefix homes (give one a prefix: channel_prefixes). When a prefix's
 *   home goes, its keys come home to the next covering prefix's group (else group 0) for groups
 *   with prefixes, and to each island itself;
 *   an island's waits parked at the dying home are rehomed to group 0 and served there, while its
 *   later waits on those keys are its own (a documented gap). An island homes nothing for another
 *   group, so its teardown forwards none of its own keys' messages: they die with it, counted, as a
 *   Stage 1 group's do. A group with no prefix and exec_group::options::island false (S3d: action
 *   groups; S3b: spawn groups) is no island: the keys no prefix covers are homed at group 0 for it
 *   (it registers "", which the router keeps apart from prefixes), it turns the router on, and it
 *   homes nothing.
 * - **When the router is on** (active()): while a group other than group 0 has a registered
 *   prefix, or a remote-waiter record exists at some home. Off, no scheduler consults it (RT-1):
 *   messaging is today's, one scheduler at a time.
 * - **The ordered ingress** (async_scheduler, S2b.1). post_message's messages, post_control's
 *   commands and router entries share one queue, applied in post order; the lock port's posts come
 *   before it in a drain, and settled async calls after it. A drain that throws puts back what it
 *   had not applied, ahead of later posts (S0.7); the entry that threw is not put back (it may
 *   have half happened) and is counted (throw_dropped): a command still gets done(false) (a kill
 *   that killed its process before it threw, done(true)), and only
 *   a deliver that did not patch its frame goes back to its home as a stale one does (a requeue,
 *   or dropped when requeue_if_stale is false), with a subscribe for its wait (the same seq): the
 *   process still waits, and its record was used.
 * - **The protocol** (td 4.6, route_entry's kinds). msg-send in S on a key homed at H != S posts
 *   `send` to H; H applies it as a local msg-send there: each current waiter gets it, a local one
 *   at once, a remote one by a `deliver` to its group (one envelope copy per receiving group);
 *   with none, it joins H's pending FIFO. msg-recv in R on a key homed at H != R parks the process
 *   with a new recv_seq and posts `subscribe`; H answers from its pending FIFO with a `deliver`,
 *   or records a remote waiter. R applies a `deliver` by pid and seq (async_scheduler::deliver_to);
 *   a stale one (the process no longer waits with that seq) goes back to H as a `requeue`, which H
 *   gives to the next waiter (the earliest local waiter, else the earliest host that waits there,
 *   else the earliest record), else puts at
 *   the front of the FIFO, past its cap. A deliver that the receiving group's done handle refuses
 *   is stale at once: H applies it as that requeue (or drops it when requeue_if_stale is false);
 *   one its closed handle takes into its late queue goes back as a stale one at its teardown. A
 *   timed-out, killed or reaped remote wait posts `unsubscribe`.
 * - **Broadcasts.** A send that a local waiter at H took sends its remote copies with
 *   requeue_if_stale false (a stale one is dropped, counted). One that reached no local waiter and
 *   one remote waiter is untracked (broadcast 0, a stale copy requeued). One that reached no local
 *   waiter and k >= 2 remote waiters is tracked at H by an id unique in the app
 *   (exec_router::new_broadcast_id): each copy answers `taken` or `requeue`; if every copy comes
 *   back stale H applies it once as a requeue, and a stale copy of one already taken is dropped. A
 *   home torn down with copies outstanding forwards its tracker (`adopt`), which the new home takes
 *   over, so the copies' late answers find it (an answer posted to the torn-down home goes on by
 *   its forwarding address, below, whatever registered since). So nothing is lost and nothing is
 *   delivered twice. A requeue or taken naming an id its home does not track is applied as
 *   untracked.
 * - **The cap** (state_exec.groups.ingress_cap, default 65536, 0: none). Only `send` entries and a
 *   host's post_message of a key without '#' count (a '#' key's post is a runtime reply, a
 *   completion: never capped); past the cap they are refused (msg-send's {status "error", reason
 *   "ingress full"}; post_message returns false). Controls, deliver, requeue, subscribe,
 *   unsubscribe, taken, adopt, uncapped sends (rehomed messages), completions and lock posts never
 *   count. An uncapped send that finds no waiter joins the pending FIFO past max_pending_messages:
 *   a message a home accepted is never dropped by its move.
 * - **Teardown and rehoming.** A group's teardown, holding its token after the lock port's close
 *   and before the kills (async_scheduler::leave_router), as amended in S2b.R3 (no poster waits):
 *   (1) closes its handle: its scheduler takes no post through it from then on, and until the
 *   handle is done (3) a router entry posted through it (group_ref::post: any kind, any thread, no
 *   cap) goes into the handle's late queue; a host's post or command through the handle is
 *   refused. (2) Sends what it holds on, in the order it took it: the pending messages of every
 *   key it homed (uncapped sends, FIFO order), its remote-waiter records (subscribes with the same
 *   seq), its broadcast trackers (adopt), then its queued messages and router entries in queue
 *   order, then its late entries in arrival order, again until none are left; when a round's batch
 *   does not shrink, reaches the ingress cap, or a few rounds have gone (posters as fast as its
 *   forward), it seals the handle: from then on only another teardown's forward is taken into the
 *   late queue, and any other poster waits (yielding, then sleeping briefly) until the handle is
 *   done. A teardown's forward never waits (its kills, after it is done, may wait on another sealed
 *   home), and a sealed one has only a finite number of entries left to forward, so the wait is
 *   bounded and no cycle of waits can form. A host post or send
 *   of a key it homed as an uncapped send; a deliver as a stale one (a requeue to the home that
 *   sent it, or dropped when requeue_if_stale is false); the rest as they are. A key it did not
 *   home (a '#' key, an island's own) has its messages and sends die with it, counted. Each key's
 *   entries go to one target for the whole teardown: the key's home among the groups open when
 *   its first entry goes (exec_router::new_home_of), then wherever that entry went. A group that
 *   registered a prefix forwards so even once unregistered (Ariadne's move unregisters it early)
 *   and even for a key a longer prefix registered later covers; an island forwards no message
 *   (above). (3) Then, under the handle's lock with the late queue empty, unregisters its
 *   prefixes, keeps each key's target as the handle's forwarding address, and marks the handle
 *   done. A post through a done handle is refused, and its poster goes on at once to the handle's
 *   address for the key (group_ref::forwarded), else the key's home (home_of), else, when that is
 *   the same handle (group 0 during ~app, never unregistered), new_home_of; none left: the entry
 *   is dropped, counted. Every target was open when it was chosen, so no forward comes back to a
 *   teardown that sent it (but a deliver's requeue, which goes to the home that sent the deliver,
 *   and is made at most once per entry): two teardowns at once both end, and each entry reaches
 *   its key's state after the state. A throw still unregisters and marks the handle done (no group
 * stays closed and registered), and a second leave_router finds nothing to do. Its kills then post
 *   unsubscribes for its processes' remote waits. A handle closed outside leave_router (group 0's
 *   at ~app; a group whose constructor threw) is done at once: the destructor sends its late
 *   entries on as it does the router entries still posted to its scheduler (S2-Q10).
 * - **Host posts.** async_scheduler::post_message on a key homed elsewhere (router on) forwards
 *   it to the home as a send. exec_pool::post_message posts to the key's home. group_ref's
 *   post_message posts into that group, unrouted (the caller chose it).
 * - **The owner rule** (S2-Q7, S2-Q8; scheduler_base::control_as). Locally, a caller with owner ""
 *   (an unowned process, a host) sees and controls every process, as today; one with owner X only
 *   X's: kill, pause, resume, ps and inspect. Across groups only a caller with a non-empty owner
 *   reaches a pid the directory gives that owner: kill, pause and resume are posted there and give
 *   #t ("requested"), or #f when that group is being torn down (its handle closed); anything else
 *   gives #f, as an unknown pid does.
 * - **The directory** is written by the scheduler that issues a pid, at execute, fork and restore
 *   (Stage 3: a move moves it; a spawn entry's poster, which drew the pid, writes it), and at reap;
 * a pid is in it from its creation until its reap, so a process made since its group's last publish
 * is found (Stage M, MC.8: a pid whose family moved away stays, marked, until the host forgets
 * it).
 * - **Published info** (S2-Q9): each scheduler with a router publishes at the end of every run
 *   loop, whichever driver ran it; the rows are rebuilt when the process table's generation moved
 *   (create, reap, status, priority, floor) or a process's lock holds differ from its row's
 *   (compared at each publish), and steps, seconds and memory refresh at most every 100 ms.
 * - **Lock order:** a group_ref's lock, then the target's ingress mutex, then its wake notifier's
 *   lock, then the pool's ready-queue mutex; a group_ref's lock, then its late queue's mutex; one
 *   group_ref lock at a time, never re-entered, and nothing is routed while one is held, but a
 *   teardown's step (3) unregisters under its own handle's lock. The router's and the directory's
 *   own mutexes are leaves: nothing is posted, no group_ref lock is taken, and no scheduler is
 *   built, while either is held.
 * - **Stage 3** (S3a; S3-Q3, S3-Q7, S3-Q10; async_scheduler.h's rules for posted processes). A
 *   move's directory entry moves (exec_directory::move) inside the detach's post of the adopt,
 *   before the adopt is pushed: the order is the target's group_ref lock, the source's and the
 *   target's ingress mutexes (taken together, std::scoped_lock: the only place two ingress mutexes
 *   nest), then a directory shard's mutex, still a leaf. A command posted for a pid that moved on
 *   (the moved-to map) is posted on to its target with no group_ref lock held. The router also
 *   keeps an owner gate per owner (detail::owner_gate: pool.kill_owner closes it while what is in
 *   flight for the owner across groups lands) and the spawn-target registry (a host's spawn set
 *   per owner, which spawn-isolated finds by its caller's owner; owner "" is never registered).
 *   Their mutex is a leaf too.
 */
#ifndef CVC_STATE_EXEC_EXEC_ROUTER_H
#define CVC_STATE_EXEC_EXEC_ROUTER_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cvc/state/state_exec/scheduler_base.h> // control_cmd, published_process
#include <cvc/state/state_exec/types.h>          // value_t
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cvc {
class app;
}

namespace cvc::state_exec {

class async_scheduler;
class exec_group;

namespace detail {
struct route_target;  // exec_router.cpp: the scheduler a group_ref posts to, under its lock
struct route_entry;   // below
struct spawn_targets; // detail/spawn_targets.h (Stage 3): a host's spawn set for one owner

/// An owner's gate (Stage 3, S3-Q10): pool.kill_owner closes it for its rounds and waits until
/// nothing is in flight. A spawn entry or an adopt posted across groups for the owner counts in
/// it from its post until its target applies or refuses it; an entry applied while the gate is
/// closing is refused (a spawn) or killed (an adopt). Any thread. The router hands out one per
/// owner while anything holds it (exec_router::owner_gate).
struct owner_gate {
  /// Count one entry in flight, unless the gate is closing: then nothing is counted, and false.
  /// Sequentially consistent against close(): a poster either sees it closing, or the closer's wait
  /// sees the count.
  bool enter() noexcept {
    in_flight_.fetch_add(1, std::memory_order_seq_cst);
    if (closing_.load(std::memory_order_seq_cst) == 0)
      return true;
    leave();
    return false;
  }
  /// One entry entered is applied or refused at its target (or its post was refused).
  void leave() noexcept { in_flight_.fetch_sub(1, std::memory_order_seq_cst); }
  /// pool.kill_owner, before its rounds; reopen() after the wait. Two closers nest.
  void close() noexcept { closing_.fetch_add(1, std::memory_order_seq_cst); }
  void reopen() noexcept { closing_.fetch_sub(1, std::memory_order_seq_cst); }
  bool closing() const noexcept { return closing_.load(std::memory_order_seq_cst) != 0; }
  /// Entries entered and not yet applied or refused.
  std::uint64_t in_flight() const noexcept { return in_flight_.load(std::memory_order_seq_cst); }

private:
  std::atomic<int> closing_{0};
  std::atomic<std::uint64_t> in_flight_{0};
};
} // namespace detail

/// A group as the router and the directory name it: the app's group 0 (app::exec_scheduler()) or
/// an exec_group. Any thread may copy one and post through it. Its group's teardown closes it
/// before the scheduler goes: from then on no post through it touches the scheduler (a post holds
/// the handle's lock while it pushes, and the close waits for it). Until the teardown marks it done
/// (the header's "Teardown and rehoming", S2b.R3), a router entry posted through it goes into its
/// late queue, which the teardown forwards; once done, a post returns false and the handle keeps
/// the teardown's forwarding addresses. Empty (default-constructed): no group, and a post returns
/// false.
class group_ref {
public:
  group_ref() = default;
  /// A handle for `sched`: group 0 when `group` is null. Its owner makes it once, gives it to the
  /// scheduler (async_scheduler::set_router), and closes it in its teardown.
  static group_ref make(async_scheduler &sched, exec_group *group);
  /// No post reaches the scheduler from now on, waiting for one in progress; router entries go into
  /// the late queue until the handle is done. Idempotent; noexcept.
  void close() const noexcept;
  /// Closed, or empty.
  bool closed() const noexcept;
  /// Done (its teardown forwarded everything, or it was closed for good), or empty.
  bool done() const noexcept;
  /// Once done: where its teardown sent `key`'s entries (empty when it sent none, or not done).
  group_ref forwarded(std::string_view key) const;
  /// The teardown's step (3) (async_scheduler::leave_router), on its owner's thread, once closed:
  /// with late entries queued, moves them into `late` and returns false (the teardown forwards them
  /// and calls again); with none, runs `at_done` (the unregister), keeps `addresses` (key -> the
  /// group its entries went to) and marks the handle done, all under its lock, and returns true.
  /// True at once when already done.
  bool finish(std::vector<detail::route_entry> &late,
              std::unordered_map<std::string, group_ref> &addresses,
              const std::function<void()> &at_done) const;
  /// The teardown's backstop (leave_router, on its owner's thread, once closed): from now on only a
  /// teardown's forward is taken into the late queue; any other poster waits until done.
  void seal() const;
  /// Close and mark done at once, with no forwarding addresses (a teardown outside leave_router:
  /// ~async_scheduler, a throw), and return the late entries for the caller to refuse.
  std::vector<detail::route_entry> close_for_good() const noexcept;
  explicit operator bool() const noexcept { return t_ != nullptr; }
  bool is_group0() const noexcept;
  /// The exec_group, or null for group 0 (and an empty handle). For identity and logs: nothing is
  /// called through it.
  exec_group *group() const noexcept;
  /// Its group's creation order in its app (group 0: 0): deterministic orders, logs.
  std::uint64_t id() const noexcept;
  bool operator==(const group_ref &o) const noexcept { return t_ == o.t_; }
  bool operator!=(const group_ref &o) const noexcept { return t_ != o.t_; }

  /// What try_post did with an entry.
  enum class post_result : std::uint8_t {
    taken,   ///< into the group's ingress, or its late queue
    refused, ///< the open group refused it (a capped send at its cap)
    sealed,  ///< closed and sealed, not `teardown`: its poster waits for done, then goes on
    done,    ///< done (or empty): its poster goes on by the forwarding address
  };
  /// Push `e` into the group's ordered ingress (async_scheduler::post_route), any thread; once
  /// closed, into the late queue until done (once sealed, only a `teardown`'s forward). Never
  /// waits.
  post_result try_post(detail::route_entry e, bool teardown = false) const;
  /// try_post, true when taken.
  bool post(detail::route_entry e, bool teardown = false) const;
  /// A host's post of `value` on `key` into this group's ingress, unrouted (the caller chose the
  /// group; a key without '#' counts against its cap): false once closed, or refused. To post to a
  /// key's home, use exec_router::post_message.
  bool post_message(const std::string &key, const value_t &value) const;
  /// async_scheduler::post_control through the handle: false once closed, and then `cmd`'s done
  /// is never called (the caller knows from the result).
  bool post_control(int pid, control_cmd cmd) const;
  /// post_control, taking `cmd` only when a scheduler queued it (`*taken` says so): refused by a
  /// closed handle, `cmd` is left as it was, so the caller can post it elsewhere (the router does,
  /// after reading the directory again).
  bool post_control_ref(int pid, control_cmd &cmd, bool *taken = nullptr) const;
  /// While the handle is open, run `fn` with its scheduler, which stays alive for the call, and
  /// return true; false once closed. For the scheduler's any-thread members only (published_info,
  /// ingress_counters, ...): `fn` must not post through this handle, nor block on the group.
  bool visit(const std::function<void(async_scheduler &)> &fn) const;

private:
  std::shared_ptr<detail::route_target> t_;
};

namespace detail {
/// A router entry (td 4.6, S2-Q10), posted to a group's ordered ingress and applied in its drain,
/// in post order with its messages and commands. `key` is always the resolved channel key.
struct route_entry {
  enum class kind : std::uint8_t {
    /// key, value: a msg-send (or a host's post) for the key's home H, applied there as a local
    /// msg-send; counts against H's cap unless `uncapped`.
    send,
    /// key, from, pid, seq, deadline: pid, in group `from`, waits on key with that seq; H answers
    /// with a deliver from its pending FIFO, or records a remote waiter.
    subscribe,
    /// key, from, pid, seq: that wait ended (a timeout, a kill); H drops its record. A record
    /// already used means a deliver is in flight: it comes back as a requeue if stale.
    unsubscribe,
    /// key, from (the home), pid, seq, value, broadcast, requeue_if_stale: for pid if it still
    /// waits on key with that seq (deliver_to); else stale: a requeue to `from` (or dropped,
    /// counted, when requeue_if_stale is false).
    deliver,
    /// key, value, broadcast: a stale delivery back at its home: the next waiter, else the front
    /// of the pending FIFO, past max_pending_messages; never capped.
    requeue,
    /// key, broadcast: a tracked broadcast copy reached its waiter.
    taken,
    /// key, value, broadcast, outstanding, taken: a tracker its home's teardown forwards (S2b.0a);
    /// the new home tracks the broadcast from there, so its copies' late answers find it.
    adopt,
  };
  kind what = kind::send;
  std::string key;
  value_t value;
  group_ref from;
  int pid = -1;
  std::uint64_t seq = 0;
  /// subscribe: the timed wait's deadline (H skips a record past it), or none.
  std::optional<std::chrono::steady_clock::time_point> deadline;
  /// deliver, requeue, taken: a tracked broadcast's id at its home; 0: untracked.
  std::uint64_t broadcast = 0;
  /// deliver: a stale copy goes back as a requeue; false when a local waiter at the home took the
  /// message, so a stale copy is dropped.
  bool requeue_if_stale = true;
  /// send: never refused, never counted, and past max_pending_messages when it finds no waiter (a
  /// rehomed message).
  bool uncapped = false;
  /// send: IO-1b, a copy a tee made at the primary's home, or a message a family's restore sent on:
  /// delivered without the key's own copies (a copy is one hop, and a restored message had its
  /// copies when it was first taken). A send neither this nor uncapped is copied at its home.
  bool copy = false;
  /// deliver: IO-1, the key's home closed it and its queue is drained: `value` is nil after done
  /// (the receive gives nil), else the close's error, raised at the receive.
  bool ended = false;
  /// adopt: the copies that have not answered yet, and whether one was taken.
  std::uint32_t outstanding = 0;
  bool taken = false;
};
} // namespace detail

/// Stage M (MC.8): where a process that left the app went: the host's name for the place (SH17f's
/// sandbox process) and its pid there.
struct moved_away_to {
  std::string place;
  int pid = -1;
};

/// One pid's directory entry: its group and owner (td 4.5). Stage M (MC.8): or, for a process
/// whose family moved to another host, where it went (`moved`, with no group).
struct directory_entry {
  int pid = -1;
  group_ref group;
  std::string owner;
  std::optional<moved_away_to> moved;
};

/// The pid directory (td 4.5, S2-Q8): the group each process of the app is in, from its creation
/// until its reap, with its owner; Stage M (MC.8): or where a process that left the app went, until
/// the host forgets it. 64 shards, each a mutex and a map. Any thread.
class exec_directory {
public:
  exec_directory();
  ~exec_directory();
  exec_directory(const exec_directory &) = delete;
  exec_directory &operator=(const exec_directory &) = delete;

  /// The scheduler that issued `pid` (execute, fork, restore; Stage 3: move). Replaces an entry
  /// for the same pid (a debug build asserts there is none).
  void add(int pid, const group_ref &group, const std::string &owner);
  /// At reap. Nothing for an unknown pid, nor for one that moved away (forget_moved_away).
  void remove(int pid) noexcept;
  /// Stage 3 (S3-Q7): a moved process's entry now names `to`, its owner kept. Called inside the
  /// target's post_process (under its ingress mutex); the entry must exist and name the source (a
  /// debug build asserts it exists).
  void move(int pid, const group_ref &to);
  /// Stage M (MC.8): `pid`'s process left the app with its family for `place`, where it is
  /// `new_pid` (td 4.20: "moved to <place>, pid <n>"). Its entry keeps its owner, names no group
  /// from now on, and stays, its reap here included, until forget_moved_away. False (nothing done)
  /// when the directory has no entry for `pid`: call it before the copy here is reaped.
  bool move_away(int pid, const std::string &place, int new_pid);
  /// Stage M (MC.8): drop a moved-away entry, once the host knows its family ended there. Nothing
  /// for an entry that did not move away.
  void forget_moved_away(int pid) noexcept;
  /// Stage M (MC.8): drop every entry that moved away to `place` (its family ended there, or the
  /// place itself did: a sandbox process that crashed). Returns how many.
  std::size_t forget_moved_away_to(const std::string &place) noexcept;
  std::optional<directory_entry> find(int pid) const;
  /// The groups with a process of `owner` (each once, by group id): pool.kill_owner's targets.
  std::vector<group_ref> groups_of(const std::string &owner) const;
  std::size_t size() const;

private:
  struct shard;
  std::unique_ptr<shard[]> shards_;
};

/// The app's router (td 4.6, S2-Q10): channel homes by registered prefix, and the host entry points
/// the pool forwards to. Any thread, unless a member says otherwise.
class exec_router {
public:
  explicit exec_router(cvc::app *app);
  ~exec_router();
  exec_router(const exec_router &) = delete;
  exec_router &operator=(const exec_router &) = delete;

  /// `group` is the home of the keys under `prefix` ("" is group 0's, the default home). Group 0
  /// registers "" when it is built; Ariadne a document group its prefix, a pooled Exec its chroot
  /// (exec_group::options::channel_prefixes, registered by the group's constructor). The epoch
  /// moves. One that turns the router on posts group 0 a no-op after the router's lock is
  /// released, when group 0 holds a message or a count it published before the router went off,
  /// or another thread holds its token (so whether it does is not known), so a group 0 idle
  /// meanwhile is pumped and publishes its pending counts (R2b SF-2, F-D). To know, it tries
  /// group 0's pump token for a moment on the calling thread, never waiting for it, as pycvc's
  /// run_all and kill_owner's drain take it from other threads (F-E): a frame that tries it in
  /// that moment skips group 0 once, and a debug or CVC_EXEC_VERIFY host that calls group 0
  /// without owning its pump in that moment fails verification, as with those.
  void register_prefix(const group_ref &group, std::string prefix);
  /// Drop every prefix `group` registered (its teardown, async_scheduler::leave_router). The epoch
  /// moves.
  void unregister(const group_ref &group);
  /// The key's home: the longest registered prefix covering it, else group 0 (built now if it is
  /// not yet). Uncached: each scheduler caches its lookups, a capped map checked against epoch().
  /// Counted in consulted(). Not for a '#' key (never routed).
  group_ref home_of(std::string_view key) const;
  /// home_of, with every closed group's prefixes left out: where a teardown first forwards a key's
  /// entries (exec_router.h, "Teardown and rehoming"). Not counted in consulted().
  group_ref new_home_of(std::string_view key) const;
  /// The group whose registered prefix (not group 0's "") covers `key`, the longest; empty when
  /// none does. Never builds group 0: an island's lookup (its keys no prefix covers are its own).
  /// Counted in consulted().
  group_ref prefix_home_of(std::string_view key) const;
  /// Whether `group` registered a prefix (group 0's "" counts): a group that did not is an island
  /// (the header's rule), whose keys no other group's prefix covers stay its own.
  bool has_prefix(const group_ref &group) const;
  /// Whether a group (other than group 0) has registered exactly `prefix` and not unregistered it:
  /// a host that gives each of its groups a prefix of its own refuses one already taken (pycvc's
  /// ExecPool). Equal prefixes would leave one key two candidate homes, the first registered
  /// winning.
  bool prefix_registered(std::string_view prefix) const;
  /// A tracked broadcast's id, unique in the app (never 0).
  std::uint64_t new_broadcast_id() noexcept;
  /// Whether the router is on (the header's rule): two atomic loads, inline, since every message
  /// operation of a scheduler with a router asks it first.
  bool active() const noexcept {
    return others_.load(std::memory_order_acquire) > 0 ||
           remote_waiters_.load(std::memory_order_acquire) > 0;
  }
  /// Moves at every registration and unregistration: a scheduler's cache of homes is stale once it
  /// differs.
  std::uint64_t epoch() const noexcept;
  /// home_of() calls so far (RT-1: none with one group).
  std::uint64_t consulted() const noexcept;
  /// A home recorded a remote waiter (+1), or dropped or used one (-1): the router stays on while
  /// any exists.
  void note_remote_waiters(int delta) noexcept;

  /// Stage M (MC.8): what a control for a moved-away pid (exec_directory::move_away) is handed to:
  /// the host's way to the place it went (SH17 4.4: the shell's pipe to the sandbox process). It
  /// returns whether it took the command. Called on the thread that applies the control (a
  /// program's (kill pid) through control_as, a posted command, exec_router::post_control), with no
  /// lock held, on several threads at once, and possibly once more on another thread after
  /// set_moved_away_forwarder(nullptr) returns there; it must not block for long, post to the
  /// calling scheduler, or call the command's done (its caller does). Only a kill, pause, resume,
  /// signal or set_priority reaches it: a query (its function runs here), a move or a kill_owner
  /// for a moved-away pid is refused. Unset: refused.
  using moved_away_forwarder = std::function<bool(const directory_entry &, const control_cmd &)>;
  void set_moved_away_forwarder(moved_away_forwarder f);
  /// The forwarder's answer for `entry` (which moved away), or false with none set or for a kind
  /// it doesn't take (a query, a move, a kill_owner).
  bool forward_moved_away(const directory_entry &entry, const control_cmd &cmd) const;
  /// Stage M (MC.8): where `pid`'s process went, if its family moved away
  /// (exec_directory::move_away): the place and its pid there, for a host's (ps) and (inspect)
  /// rows. nullopt for any other pid.
  std::optional<moved_away_to> moved_away(int pid) const;

  exec_directory &directory() noexcept { return directory_; }
  const exec_directory &directory() const noexcept { return directory_; }
  cvc::app *app() const noexcept { return app_; }

  // --- The host entry points (exec_pool's, S2b) ---

  /// Post `value` on resolved key `key` to its home as a host's post (exec_pool::post_message):
  /// group 0's post_message while the router is off. False when the home refused it (its cap).
  bool post_message(const std::string &key, const value_t &value);
  /// Post `cmd` to the group the directory has `pid` in: true when it took it (its done is then
  /// called once, there; for a pid that moved away, by the forwarder's taking it, here on the
  /// calling thread, before this returns); false for a pid not in the directory, a closed group or
  /// a moved-away pid the forwarder didn't take (done not called).
  bool post_control(int pid, control_cmd cmd);
  /// `pid`'s row as its group last published it; nullopt for a pid not in the directory or not
  /// published since its creation.
  std::optional<published_process> info(int pid) const;
  /// S2c (S2-Q8): `owner`'s rows in every group but `except`, as each last published them, in pid
  /// order, for a merged (ps): the groups the directory has a process of `owner` in, each one's
  /// rows of that owner, one per pid the directory still has outside `except`: from the group
  /// it places the pid in, else (mid-move, that group's row not read) from the lowest group id
  /// that has one. The groups are read twice, so a process moved once during the call is
  /// listed. A pid the directory places in `except` is the caller's to list. A process made
  /// since its group's last publish is not listed yet. Empty for owner "" (an unowned caller's
  /// ps stays local).
  std::vector<published_process> owner_rows(const std::string &owner,
                                            const async_scheduler *except) const;
  /// S2c (MS-11): `key`'s pending count as its home last published it
  /// (async_scheduler::published_pending), for msg-pending in a group the key is not homed in; 0
  /// while the router is off or the home is closed.
  std::size_t published_pending(const std::string &key) const;

  // --- Stage 3 (S3a; S3-Q3, S3-Q10): owner gates and the spawn-target registry ---

  /// `owner`'s gate, made now if nothing holds one: every caller gets the same gate while any
  /// holds it. Any thread.
  std::shared_ptr<detail::owner_gate> owner_gate(const std::string &owner);
  /// Register `targets` as `owner`'s spawn set (its host's thread). Throws std::invalid_argument
  /// for owner "" or a null `targets`, and std::logic_error when `owner` has one already.
  void register_spawn_targets(const std::string &owner,
                              std::shared_ptr<detail::spawn_targets> targets);
  /// Drop `owner`'s registration (nothing when it has none). A caller holding the set from
  /// spawn_targets_of keeps it alive.
  void unregister_spawn_targets(const std::string &owner);
  /// `owner`'s spawn set, shared, or null (owner "" included). Any thread.
  std::shared_ptr<detail::spawn_targets> spawn_targets_of(const std::string &owner) const;

private:
  struct impl;
  cvc::app *const app_;
  exec_directory directory_;
  std::unique_ptr<impl> impl_;
  std::atomic<int> others_{0};          // registrations of groups other than group 0 (active())
  std::atomic<long> remote_waiters_{0}; // note_remote_waiters (active())
  // Stage 3 (exec_control.cpp): owner gates (weak, pruned as they expire) and spawn sets by owner,
  // under stage3_mu_, a leaf.
  mutable std::mutex stage3_mu_;
  // Stage M (MC.8): set_moved_away_forwarder's, under stage3_mu_ (copied out before it is called).
  std::shared_ptr<const moved_away_forwarder> moved_away_;
  std::unordered_map<std::string, std::weak_ptr<detail::owner_gate>> gates_;
  std::unordered_map<std::string, std::shared_ptr<detail::spawn_targets>> spawn_targets_;
};

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_EXEC_ROUTER_H

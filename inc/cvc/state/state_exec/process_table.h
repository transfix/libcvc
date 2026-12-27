/**
 * @file process_table.h
 * @brief The schedulers' process table: every process by pid, and the indexes a step uses.
 *
 * Both schedulers keep their processes here. Besides the pid map (which keeps an ended process
 * until it is reaped, so its result stays readable), the table keeps what a step needs without
 * scanning every process:
 *
 * - a run queue: the ready and running processes that are not frozen (set_frozen), in pid order
 *   within a level (one level, or one per priority for the priority policies), with order
 *   statistics (a Fenwick tree over the processes' slots), so the k-th of them is found in
 *   O(log n). That is what the round-robin pick needs to stay exactly what it was: the pid-sorted
 *   runnable list indexed by rr_index;
 * - a timer heap of the sleepers' wake_time and the timed waits' recv_deadline;
 * - the processes waiting for a message, by channel (recv_path);
 * - the processes parked until the next frame (awaiting_frame), and those with state watches;
 * - counts of the sleepers and receivers (the sync scheduler's has_runnable()), and of the lock
 *   waiters (docs/STATE_EXEC_LOCKS.md 8.7), whose lock deadlines are timers too.
 *
 * The scheduler changes a process's status, priority and wait fields itself, then calls update()
 * (set_status() for a status change), which brings the indexes in line with the fields. An ended
 * process leaves every index; it stays in the map until erase(). Scheduler-thread only, like the
 * schedulers.
 */
#ifndef CVC_STATE_EXEC_PROCESS_TABLE_H
#define CVC_STATE_EXEC_PROCESS_TABLE_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cvc/state/state_exec/process.h>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace cvc {
class state;
}

namespace cvc::state_exec::detail {

/// `t` plus `seconds`, saturating: an infinite or huge `seconds` gives the clock's last time
/// point (a plain duration_cast of one overflows), a negative or NaN one gives `t`.
std::chrono::steady_clock::time_point time_after(std::chrono::steady_clock::time_point t,
                                                 double seconds);
/// Whether `seconds` have passed from `from` to `now`, the elapsed time compared as double
/// seconds (async_call::past_timeout()). Never for a NaN `seconds`.
bool seconds_passed(std::chrono::steady_clock::time_point from,
                    std::chrono::steady_clock::time_point now, double seconds);
/// The first time point from `from` on at which seconds_passed(from, it, seconds) holds: `from`
/// for zero or negative `seconds`, nullopt when there is none (NaN, infinite, or past the clock's
/// last time point). time_after(from, seconds) is near it, but may be on either side of it.
std::optional<std::chrono::steady_clock::time_point>
first_time_passed(std::chrono::steady_clock::time_point from, double seconds);

class process_table {
public:
  using clock = std::chrono::steady_clock;
  using map_type = std::unordered_map<int, process_ptr>;

  /// `by_priority`: a run-queue level per priority (the priority policies); otherwise one level.
  explicit process_table(bool by_priority = false);
  process_table(const process_table &) = delete;
  process_table &operator=(const process_table &) = delete;

  // --- The processes by pid, ended ones included ---

  const map_type &all() const { return map_; }
  std::size_t size() const { return map_.size(); }
  process *find(int pid) const {
    const auto it = map_.find(pid);
    return it == map_.end() ? nullptr : it->second.get();
  }

  /// Add `p` and index it. A live process's pid must be higher than every pid added before it
  /// (the run queue's slots are in pid order). Its table entry starts afresh. A bad_alloc leaves
  /// the table as it was (but for a compaction of the run queue, and an empty level or channel
  /// bucket made ready for it), and `p` in no index.
  const process_ptr &insert(process_ptr p);
  /// Drop an ended process. False (nothing done) for an unknown pid or a live one.
  bool erase(int pid);
  /// Stage 3 (S3-Q6): take a live process out of every index and the map, its slot released, as
  /// a move's detach does: null for an unknown pid or an ended one. The generation moves. The
  /// caller made sure it is in no wait (ready or paused, not running, current or in a run).
  process_ptr detach(int pid);
  /// Stage 3 (S3-Q6): add `p`, a pid no live process here has, at its pid's place among the live
  /// slots (binary search), renumbering the later slots and the last-picked slot and rebuilding the
  /// Fenwick trees, so the run queue stays in pid order whatever pid it brings (a spawn entry's
  /// drawn pid, an adopted process). O(n). With `rr_index` given (the scheduler's round-robin
  /// index), it moves past the insert point, so the next pick is the one it would have been.
  /// Its table entry starts afresh, as insert's does. A bad_alloc leaves the table as insert's
  /// does.
  const process_ptr &insert_ordered(process_ptr p, int *rr_index = nullptr);

  /// Bring the indexes in line with `p`'s status, priority, wake_time, recv_path,
  /// recv_deadline, awaiting_frame and watch_handlers. Call it after changing any of them. It
  /// allocates before it changes any index, so a bad_alloc leaves the indexes as they were (an
  /// empty level or channel bucket may be made ready): the caller puts back the fields it changed.
  void update(process &p);
  /// Set `p`'s status. Between ready and running no index changes.
  void set_status(process &p, process_status s) {
    const bool was = p.status == process_status::ready || p.status == process_status::running;
    p.status = s;
    if (!was || (s != process_status::ready && s != process_status::running))
      update(p);
  }
  /// Stage M (MC.3a): freeze `p` (out of the run queue whatever its status, until it is thawed) or
  /// thaw it. Its waits stay indexed, so a wake that falls due while it is frozen readies it as
  /// usual, and it runs once thawed.
  void set_frozen(process &p, bool frozen) {
    p.table.frozen = frozen;
    update(p);
  }

  // --- The run queue: the ready and running processes ---

  /// Stage S: a run of `p` begins. Until end_run(), a process that enters the run queue at a
  /// strictly better level than p's raises preempted(), which ends the run, and so does p
  /// re-levelled to a worse one (update(): a set-priority, a boost withdrawn), since another may
  /// now be better; re-levelled to a better one, the run goes on at it. So the best level is run
  /// within one step (round robin has one level: never).
  void begin_run(const process &p) noexcept {
    runner_ = &p;
    run_level_ = level_key(p);
    preempted_ = false;
  }
  void end_run() noexcept {
    runner_ = nullptr;
    run_level_ = no_run;
  }
  bool preempted() const noexcept { return preempted_; }
  /// Stage 3: the process a run is running (begin_run), or null (a move refuses it, S3-Q7).
  const process *runner() const noexcept { return runner_; }

  std::size_t runnable_count() const { return queued_; }
  /// Stage 2 (S2a, S2-Q4, S2-Q13): the best (lowest) effective priority among the ready and
  /// running processes, the run-queue level a pick would take (0 for every process under round
  /// robin, whose one level is 0); nullopt when none is runnable. O(levels).
  std::optional<int> best_runnable() const;
  /// Stage 2 (S2b, S2-Q9): moves at an insert, an erase, a status change and a priority or floor
  /// change (update(), erase(), a floor set), so a publisher rebuilds its rows only when it moved;
  /// lock holds do not move it (the lock files are frozen: a publish compares them). Owner only.
  std::uint64_t generation() const noexcept { return generation_; }
  void bump_generation() noexcept { ++generation_; }
  /// The round-robin pick (round_robin, and priority_rr within the best priority): the
  /// `rr_index`-th (mod the count) of the runnable processes in pid order; rr_index becomes the
  /// next index. nullptr when none is runnable.
  const process_ptr *pick_round_robin(int &rr_index);
  /// The priority pick: the lowest pid of the best (lowest) priority. nullptr when none.
  const process_ptr *pick_first();

  // --- Counts and lists ---

  /// Waiting with a wake_time / waiting with a recv_path.
  std::size_t sleeping_count() const { return sleeping_; }
  std::size_t receiving_count() const { return receiving_; }
  /// Live processes with a deadline: sleepers, timed waits and lock waits with a timeout.
  std::size_t timed_count() const { return timed_; }
  /// Waiting with lock_waiting (a with-lock request's ticket).
  std::size_t lock_waiting_count() const { return lock_waiting_; }
  /// Live processes whose lock deadline passed with no vector to collect them (wake_due's
  /// lock_expired_pending).
  std::size_t lock_expired_count() const { return lock_expired_; }
  /// Waiting for the next frame (awaiting_frame).
  std::size_t awaiting_count() const { return awaiting_.size(); }
  /// Live processes with state watches.
  const std::vector<process *> &watchers() const { return watchers_; }

  // --- Timers ---

  /// The earliest live deadline (wake_time, or recv_deadline of a timed wait), or nullopt.
  std::optional<clock::time_point> next_timer();
  /// Whether some timer may be due at `now` (a lower bound: an entry may be stale).
  bool timer_due(clock::time_point now) const { return !heap_.empty() && heap_.front().at <= now; }
  /// Wake what is due at `now`: a sleeper becomes ready, a timed wait expires
  /// (expire_await: its call raises TimeoutError) and becomes ready. A lock wait whose deadline
  /// passed loses its deadline and stays waiting: it is appended to `lock_expired` for the lock
  /// home to time out (lock_home::wait_expired), or, with no vector, flagged
  /// (lock_expired_pending) for take_lock_expired. Returns how many woke or expired. A bad_alloc
  /// leaves the wait it was ending as it was, still due (those before it ended).
  std::size_t wake_due(clock::time_point now, std::vector<process *> *lock_expired = nullptr);
  /// Append every live flagged lock expiry to `out` and clear the flags (O(n); call it only while
  /// lock_expired_count() is not zero). A bad_alloc hands over none.
  void take_lock_expired(std::vector<process *> &out);

  // --- Waiters ---

  /// Move the processes waiting on `path` to `out` (appended), out of the receiver index. The
  /// caller resets their recv_path and readies them (set_status), which updates the rest. A
  /// bad_alloc hands over none.
  void take_receivers(const std::string &path, std::vector<process *> &out);
  /// How many processes wait on `path` (the receiver index, no scan): IO-1's check_send.
  std::size_t receivers_on(const std::string &path) const {
    const auto it = bucket_of_.find(path);
    return it == bucket_of_.end() ? 0 : buckets_[it->second].procs.size();
  }
  /// Move the frame waiters to `out` likewise; the caller clears awaiting_frame and readies them.
  void take_awaiting(std::vector<process *> &out);

  /// Whether every index agrees with the processes' fields (O(n); for tests).
  bool check() const;

private:
  static constexpr std::uint32_t none = process::table_entry::none;
  struct level {
    int key = 0;
    std::uint32_t count = 0;
    std::vector<std::int32_t> fen; // Fenwick tree over the slots, 1-based, size cap_ + 1
  };
  struct timer_entry {
    clock::time_point at;
    int pid;
  };
  struct bucket {
    std::string path;
    std::vector<process *> procs;
  };

  level *level_for(int key, bool create);
  level *first_nonempty();
  std::uint32_t kth(const level &l, std::uint32_t k) const;
  // The queued processes of `l` in the slots before `slot` (Stage 3: insert_ordered's rr shift).
  std::uint32_t rank(const level &l, std::uint32_t slot) const;
  void fen_add(level &l, std::uint32_t slot, std::int32_t delta);
  // Room for one more slot, so assign_slot allocates nothing: a full run queue compacted (regrow,
  // its trees given room first, so it allocates nothing either), then room in slots_.
  void room_for_slot();
  void assign_slot(process &p, const process_ptr *pp);
  void release_slot(process &p);
  // With `add` (insert_ordered's newcomer), it goes in at its pid's place, and no level goes.
  void regrow(const process_ptr *add = nullptr);
  // The tree size regrow gives `live` slots.
  static std::uint32_t cap_for(std::uint32_t live);
  // Into `l`, a level found or made before (update's plan), so this allocates nothing.
  void enqueue(process &p, level &l);
  void dequeue(process &p);
  // What update(p) reads from p's fields, read once, and what it enters (plan).
  struct planned {
    bool finished = false;
    bool waiting = false;
    bool want = false;     // queued in the run queue: runnable, not frozen
    int key = 0;           // its level there (level_key)
    level *into = nullptr; // that level, when it is to be enqueued there (made, empty, if new)
    bool leaves_channel = false;    // out of its channel's bucket: it receives on none, or another
    std::uint32_t recv_into = none; // the bucket it enters, or none
    bool receiving = false;         // waiting on a channel (recv_path)
    bool awaiting = false;
    std::optional<clock::time_point> deadline; // its timer's (deadline_of)
    bool watching = false;
    bool enter_level = false; // enqueued at a level it is not queued at (found, or made, first)
    bool room = false;        // room or a bucket is to be made first (make_room, the level too)
  };
  // What update(p) reads from p's fields, the level it enters, and whether make_room has room or
  // a bucket to make. It allocates nothing; process.cpp forces it inline into update.
  planned read_plan(const process &p) const;
  // What update(p) may allocate, by r's reads, so that it then allocates nothing: room among the
  // frame waiters, the timers and the watchers it enters, its level, its channel's bucket (made,
  // empty, if the channel has none) with room for it. A bad_alloc leaves every index as it was,
  // but for an empty level or bucket made.
  void make_room(const process &p, planned &r);
  // read_plan, then make_room when it has room or a bucket to make, else level_for when there is a
  // level alone to enter (update does the same inline). insert and insert_ordered call it
  // for the room alone, before they change anything (update then plans again, finding it); a plan
  // is good only until the table next changes.
  planned plan(const process &p);
  // The bucket of channel `path`, made (empty) if it has none, with room for one more receiver;
  // a bad_alloc leaves the buckets as they were.
  std::uint32_t receiver_bucket(const std::string &path);
  void add_receiver(process &p, std::uint32_t bi);
  void remove_receiver(process &p);
  void free_bucket(std::uint32_t b);
  void push_timer(clock::time_point at, int pid);
  bool timer_live(const timer_entry &t) const;
  /// The run-queue level a process is counted in: its effective priority under a priority policy
  /// (design 8.7; its base while it inherits nothing), the one level otherwise.
  int level_key(const process &p) const { return by_priority_ ? p.effective_priority() : 0; }

  bool by_priority_;
  map_type map_;

  // Run queue: slots in pid order (null once a process ended), and a Fenwick tree per level.
  std::vector<const process_ptr *> slots_;
  std::uint32_t cap_ = 0;
  std::uint32_t dead_ = 0;
  std::vector<level> levels_; // sorted by key
  std::size_t queued_ = 0;
  std::uint64_t generation_ = 0;   // generation()
  std::uint32_t last_pick_ = none; // the slot pick_round_robin returned last (a hint)
  // Stage S: the process a run is running (begin_run) and its level, and whether a process entered
  // the run queue at a better one since, or the runner was re-levelled to a worse one.
  static constexpr int no_run = std::numeric_limits<int>::min();
  const process *runner_ = nullptr;
  int run_level_ = no_run;
  bool preempted_ = false;

  std::size_t sleeping_ = 0;
  std::size_t receiving_ = 0;
  std::size_t timed_ = 0;
  std::size_t lock_waiting_ = 0;
  std::size_t lock_expired_ = 0;

  std::vector<timer_entry> heap_; // min-heap on `at`; entries go stale, checked when popped

  std::vector<bucket> buckets_;
  std::vector<std::uint32_t> free_buckets_;
  std::unordered_map<std::string, std::uint32_t> bucket_of_;

  std::vector<process *> awaiting_;
  std::vector<process *> watchers_;
};

/// Stage 2 (S2a, S2-Q2): what wakeup::notify() calls instead of signalling while one is
/// installed (wakeup::set_notifier), with the `ctx` it was installed with. It runs on the posting
/// thread, under the wakeup's notifier lock and often under the poster's own lock (an ingress
/// mutex, a lock port's mu_), so it must not block for long, throw, post to any scheduler, or
/// take a lock its installer holds while it posts. The lock order is: the host's state, then an
/// ingress mutex or a port's mu_, then the notifier lock, then the pool's ready-queue mutex; the
/// pool never posts, installs or clears a notifier while it holds that mutex.
using wake_notifier = void (*)(void *ctx) noexcept;

/// A wakeup a thread can block on until another thread notifies it or a time comes, the time
/// kept to well under a millisecond (Windows: a high-resolution waitable timer where there is
/// one, since a timed wait on a condition variable there lasts whole ~15.6 ms timer ticks).
class wakeup {
public:
  using clock = std::chrono::steady_clock;
  wakeup();
  ~wakeup();
  wakeup(const wakeup &) = delete;
  wakeup &operator=(const wakeup &) = delete;
  /// Any thread: wake a wait_until() in progress, or the next one. While a notifier is installed
  /// (set_notifier), it calls the notifier instead, under the notifier lock, and signals nothing.
  void notify();
  /// Stage 2 (S2a, S2-Q2): install `fn(ctx)` as this wakeup's notifier (nullptr clears it, and
  /// notify() signals again). It is set under the wakeup's own small lock, which notify() holds
  /// while it calls the notifier, so this returns once no call of the old notifier runs, and none
  /// starts after: the old `ctx` may be freed then. Any thread, never from inside a notifier. An
  /// exec_pool installs one at attach and clears it at detach; ExecPool.run_all installs one on
  /// each pooled group for its batch (S2-Q6).
  void set_notifier(wake_notifier fn, void *ctx);
  /// Whether a notifier is installed (one acquire load; any thread).
  bool has_notifier() const noexcept {
    return notifier_.load(std::memory_order_acquire) != nullptr;
  }
  /// Block until notify() (true; the notification is consumed) or `t` (false). It never returns
  /// false before `t` on the steady clock, whatever the OS wait it uses does (a timer may fire
  /// early): it reads the clock and waits the rest. A `precise` wait (the schedulers ask for one
  /// for a deadline of their timer heap: a sleeper's or a timed wait's) ends on time: on Windows,
  /// whose high-resolution timer fires on a ~0.5 ms grid, its timer is set early and the last
  /// stretch (at most ~0.6 ms) is spent spinning on the CPU, watching for a notify(). A thread at
  /// normal priority runs above it meanwhile, so a busy machine hands its core back when the timer
  /// fires; it is back to normal after, unless its priority changed meanwhile, and a thread at any
  /// other priority keeps it. Any other wait may end up to that grid late and burns no CPU.
  bool wait_until(clock::time_point t, bool precise = false);

private:
  struct impl;
  std::unique_ptr<impl> impl_;
  // The notifier (set_notifier): written, and called by notify(), under notifier_mu_;
  // has_notifier() reads notifier_ alone.
  std::mutex notifier_mu_;
  std::atomic<wake_notifier> notifier_{nullptr};
  void *notifier_ctx_ = nullptr;
};

/// Counts the changes under a state tree's root (its childChanged and valueChanged signals,
/// which a write anywhere under it fires, on whichever thread writes). Two equal counts mean
/// nothing changed in between. Connected only while a scheduler needs it: every write under the
/// root pays for the slot.
class tree_changes {
public:
  tree_changes();
  ~tree_changes();
  tree_changes(const tree_changes &) = delete;
  tree_changes &operator=(const tree_changes &) = delete;
  /// Count the changes under `root` from now on (nullptr: stop counting). Watching the root
  /// it already watches does nothing, unless that node went away meanwhile (see attached()).
  void watch(cvc::state *root);
  cvc::state *root() const { return root_; }
  /// Whether the slots are still connected to root()'s signals: false once that node is gone
  /// (its signals destroyed), even if another node now has its address.
  bool attached() const;
  std::uint64_t count() const;

private:
  struct impl;
  std::unique_ptr<impl> impl_;
  cvc::state *root_ = nullptr;
};

/// The schedulers' settings live under the `state_exec` node of their tree (state_exec.defaults.*
/// and state_exec.schedulers.<id>.*). version() is a number that moves whenever one of them may
/// have changed: a write under that node (its change signals), or the node coming, going or
/// being replaced. A scheduler re-reads its settings only when it moved, so a submission or a
/// charge doesn't walk the tree for each setting, and writes elsewhere in the tree pay nothing.
/// It costs one lookup of the `state_exec` node per call. Like the watches, it relies on writes
/// firing the tree's signals: one that doesn't (state::reset with fireCallbacks=false, a node
/// operator() creates without a value) is seen at the next write under the node that does.
/// The node it counts is held while it is counted: another thread's program may delete it.
class settings_changes {
public:
  std::uint64_t version(cvc::state *root);
  /// Stop counting, and let go of the node (its root is going).
  void clear();

private:
  tree_changes changes_;
  boost::shared_ptr<cvc::state> node_; // the node changes_ is connected to
};

} // namespace cvc::state_exec::detail

#endif // CVC_STATE_EXEC_PROCESS_TABLE_H

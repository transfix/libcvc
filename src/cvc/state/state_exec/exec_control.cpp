// Stage 2's process control across groups (docs/STATE_EXEC_THREADED.md 4.5; S2.md S2b,
// S2-Q7..S2-Q9): the pid directory, the owner rule's cross-group half, and published info
// (exec_router.h has the rules).
#include <algorithm>
#include <cassert>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/detail/priority.h> // floor_of
#include <cvc/state/state_exec/exec_router.h>
#include <iterator>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace cvc::state_exec {

// --- exec_directory (S2b.2; td 4.5: 64 shards, each a mutex and a map) ---

namespace {
constexpr std::size_t kDirectoryShards = 64;
std::size_t shard_of(int pid) noexcept {
  return static_cast<std::size_t>(static_cast<unsigned>(pid)) % kDirectoryShards;
}
} // namespace

struct exec_directory::shard {
  mutable std::mutex mu;
  std::unordered_map<int, directory_entry> entries;
};

exec_directory::exec_directory() : shards_(std::make_unique<shard[]>(kDirectoryShards)) {}

exec_directory::~exec_directory() = default;

void exec_directory::add(int pid, const group_ref &group, const std::string &owner) {
  shard &s = shards_[shard_of(pid)];
  std::lock_guard<std::mutex> lock(s.mu);
  // Pids are unique in an app and an entry goes at its reap, so one already here is a live pid
  // issued twice (a pid source below a live pid, which set_pid_source refuses).
  assert(s.entries.find(pid) == s.entries.end() && "exec_directory: add replaces a live entry");
  s.entries.insert_or_assign(pid, directory_entry{pid, group, owner});
}

void exec_directory::remove(int pid) noexcept {
  shard &s = shards_[shard_of(pid)];
  std::lock_guard<std::mutex> lock(s.mu);
  // A moved-away entry (MC.8) outlives the copy here: its reap leaves it to forget_moved_away.
  if (const auto it = s.entries.find(pid); it != s.entries.end() && !it->second.moved)
    s.entries.erase(it);
}

bool exec_directory::move_away(int pid, const std::string &place, int new_pid) {
  group_ref old; // the group the entry held, let go after the lock (the shard's mutex is a leaf)
  {
    shard &s = shards_[shard_of(pid)];
    std::lock_guard<std::mutex> lock(s.mu);
    const auto it = s.entries.find(pid);
    if (it == s.entries.end())
      return false;
    old = std::exchange(it->second.group, group_ref());
    it->second.moved = moved_away_to{place, new_pid};
  }
  return true;
}

std::size_t exec_directory::forget_moved_away_to(const std::string &place) noexcept {
  std::size_t forgotten = 0;
  for (std::size_t i = 0; i < kDirectoryShards; ++i) {
    shard &s = shards_[i];
    std::lock_guard<std::mutex> lock(s.mu);
    forgotten += std::erase_if(
        s.entries, [&](const auto &e) { return e.second.moved && e.second.moved->place == place; });
  }
  return forgotten;
}

void exec_directory::forget_moved_away(int pid) noexcept {
  shard &s = shards_[shard_of(pid)];
  std::lock_guard<std::mutex> lock(s.mu);
  if (const auto it = s.entries.find(pid); it != s.entries.end() && it->second.moved)
    s.entries.erase(it);
}

std::optional<directory_entry> exec_directory::find(int pid) const {
  const shard &s = shards_[shard_of(pid)];
  std::lock_guard<std::mutex> lock(s.mu);
  const auto it = s.entries.find(pid);
  if (it == s.entries.end())
    return std::nullopt;
  return it->second;
}

std::vector<group_ref> exec_directory::groups_of(const std::string &owner) const {
  // Each group once, in group id order (creation order; group 0 first), whatever order the
  // shards' maps hold their pids in: pool.kill_owner posts in that order.
  std::vector<group_ref> out;
  for (std::size_t i = 0; i < kDirectoryShards; ++i) {
    const shard &s = shards_[i];
    std::lock_guard<std::mutex> lock(s.mu);
    for (const auto &[pid, e] : s.entries)
      if (e.owner == owner && e.group && std::find(out.begin(), out.end(), e.group) == out.end())
        out.push_back(e.group);
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const group_ref &a, const group_ref &b) { return a.id() < b.id(); });
  return out;
}

std::size_t exec_directory::size() const {
  std::size_t n = 0;
  for (std::size_t i = 0; i < kDirectoryShards; ++i) {
    std::lock_guard<std::mutex> lock(shards_[i].mu);
    n += shards_[i].entries.size();
  }
  return n;
}

void exec_directory::move(int pid, const group_ref &to) {
  // Stage 3 (S3-Q7): inside the target's post_process, under its ingress mutex; the shard's mutex
  // is still a leaf. The source's handle the entry held is let go after the lock.
  group_ref old;
  {
    shard &s = shards_[shard_of(pid)];
    std::lock_guard<std::mutex> lock(s.mu);
    const auto it = s.entries.find(pid);
    assert(it != s.entries.end() && "exec_directory: move of a pid not in the directory");
    if (it == s.entries.end())
      return;
    old = std::exchange(it->second.group, to);
  }
}

// --- Stage 3 (S3a.0; S3-Q3, S3-Q10): owner gates and the spawn-target registry ---

std::shared_ptr<detail::owner_gate> exec_router::owner_gate(const std::string &owner) {
  std::lock_guard<std::mutex> lock(stage3_mu_);
  std::weak_ptr<detail::owner_gate> &slot = gates_[owner];
  if (std::shared_ptr<detail::owner_gate> g = slot.lock())
    return g;
  auto g = std::make_shared<detail::owner_gate>();
  slot = g;
  // Gates nothing holds any more go each time the map reaches a power of two (from 64 on), so
  // pruning costs O(1) a gate made.
  if (const std::size_t n = gates_.size(); n >= 64 && (n & (n - 1)) == 0)
    for (auto it = gates_.begin(); it != gates_.end();)
      it = it->second.expired() ? gates_.erase(it) : std::next(it);
  return g;
}

void exec_router::register_spawn_targets(const std::string &owner,
                                         std::shared_ptr<detail::spawn_targets> targets) {
  if (owner.empty())
    throw std::invalid_argument("register_spawn_targets: owner \"\" has no spawn set");
  if (!targets)
    throw std::invalid_argument("register_spawn_targets: no spawn set");
  std::lock_guard<std::mutex> lock(stage3_mu_);
  if (!spawn_targets_.emplace(owner, std::move(targets)).second)
    throw std::logic_error("register_spawn_targets: owner \"" + owner +
                           "\" already has a spawn set");
}

void exec_router::unregister_spawn_targets(const std::string &owner) {
  std::shared_ptr<detail::spawn_targets> gone; // released after the lock
  std::lock_guard<std::mutex> lock(stage3_mu_);
  if (const auto it = spawn_targets_.find(owner); it != spawn_targets_.end()) {
    gone = std::move(it->second);
    spawn_targets_.erase(it);
  }
}

std::shared_ptr<detail::spawn_targets>
exec_router::spawn_targets_of(const std::string &owner) const {
  if (owner.empty())
    return nullptr;
  std::lock_guard<std::mutex> lock(stage3_mu_);
  const auto it = spawn_targets_.find(owner);
  return it == spawn_targets_.end() ? nullptr : it->second;
}

// --- The router's control entry points (S2b.5) and info (S2b.3) ---

namespace {

// Post `cmd` to the group the directory names for `pid`. Stage 3 (R3a F3): a group that moved the
// pid on and then closed its handle refuses it, its moved-to map out of reach; the directory, read
// again, names where the pid went (it moved inside the target's post). A few rounds at most: each
// is taken only when the directory changed.
// Stage M (MC.8): an entry that moved away between the reads is handed back in `moved` (false
// returned, `cmd` untouched), for the caller's forwarder.
bool post_to_directory(const exec_directory &dir, int pid, control_cmd &cmd,
                       std::optional<directory_entry> *moved = nullptr) {
  std::optional<directory_entry> e = dir.find(pid);
  for (int round = 0; e && round < 4; ++round) {
    bool taken = false;
    if (e->group.post_control_ref(pid, cmd, &taken))
      return true;
    if (taken)
      return false; // queued at a scheduler being destroyed, which refuses it (its done told)
    std::optional<directory_entry> again = dir.find(pid);
    if (again && again->moved) {
      if (moved)
        *moved = std::move(again);
      return false;
    }
    if (!again || again->group == e->group)
      return false;
    e = std::move(again);
  }
  return false;
}

} // namespace

bool exec_router::post_control(int pid, control_cmd cmd) {
  // The directory's mutex is a leaf: the entry is copied out before anything is posted.
  if (const std::optional<directory_entry> e = directory_.find(pid); e && e->moved) {
    // Stage M (MC.8): a pid that moved away is the forwarder's, its done with the answer.
    // Its done is called once when the forwarder took it (on this thread, now), never when not:
    // post_control's contract.
    const bool taken = forward_moved_away(*e, cmd);
    if (taken && cmd.done && cmd.what != control_cmd::kind::query)
      cmd.done(true);
    return taken;
  }
  std::optional<directory_entry> moved; // the family moved away between the directory's reads
  if (post_to_directory(directory_, pid, cmd, &moved))
    return true;
  if (!moved)
    return false;
  const bool taken = forward_moved_away(*moved, cmd);
  if (taken && cmd.done && cmd.what != control_cmd::kind::query)
    cmd.done(true);
  return taken;
}

void exec_router::set_moved_away_forwarder(moved_away_forwarder f) {
  auto held = f ? std::make_shared<const moved_away_forwarder>(std::move(f)) : nullptr;
  std::lock_guard<std::mutex> lock(stage3_mu_);
  moved_away_.swap(held);
}

std::optional<moved_away_to> exec_router::moved_away(int pid) const {
  const std::optional<directory_entry> e = directory_.find(pid);
  return e ? e->moved : std::nullopt;
}

bool exec_router::forward_moved_away(const directory_entry &entry, const control_cmd &cmd) const {
  std::shared_ptr<const moved_away_forwarder> f;
  {
    std::lock_guard<std::mutex> lock(stage3_mu_);
    f = moved_away_;
  }
  // Only what means something to a process elsewhere: not a query (its function must run here),
  // a move or a kill_owner.
  using kind = control_cmd::kind;
  const bool forwardable = cmd.what == kind::kill || cmd.what == kind::pause ||
                           cmd.what == kind::resume || cmd.what == kind::signal ||
                           cmd.what == kind::set_priority;
  return forwardable && f && entry.moved && (*f)(entry, cmd); // called with no lock held
}

std::optional<published_process> exec_router::info(int pid) const {
  const std::optional<directory_entry> e = directory_.find(pid);
  if (!e)
    return std::nullopt;
  std::optional<published_process> row;
  e->group.visit([&](async_scheduler &s) { row = s.published_info(pid); });
  return row;
}

std::vector<published_process> exec_router::owner_rows(const std::string &owner,
                                                       const async_scheduler *except) const {
  // S2c (S2-Q8): a merged (ps)'s other groups. Owner "" has no rights across groups (S2-Q7).
  std::vector<published_process> out;
  if (owner.empty())
    return out;
  // Each row of `owner` found, with the group it came from. A process mid-move between groups
  // always has a row in one of them: post_adopt writes the target's arriving row (which
  // published_rows includes, until the target publishes the process) in the source's drain,
  // before the directory names the target and before the source can publish again without it. A
  // read of the groups one by one can still miss it (the target read first, then the move and the
  // source's republish, then the source), so every group is read twice, the second time with
  // groups_of read again after the first's rows: by then the target has the row and the
  // directory has the target among the owner's groups. (A process moved twice during one call
  // can be missed.) A pid the directory places in `except` is the caller's to list (its table,
  // and its own arriving rows for a process moving into it: intrinsic_ps).
  // exec_coordinator::pool_rows (exec_coordinator.cpp) repeats this rule for a coordinator's jobs.
  struct found {
    published_process row;
    group_ref group;
  };
  std::vector<found> rows;
  const group_ref self = except ? except->route_self() : group_ref();
  const auto take = [&](std::vector<published_process> &&got, const group_ref &g) {
    for (published_process &r : got)
      if (r.owner == owner)
        rows.push_back({std::move(r), g});
  };
  for (int pass = 0; pass < 2; ++pass) {
    for (const group_ref &g : directory_.groups_of(owner)) {
      if (except && g == self)
        continue;
      std::vector<published_process> got;
      g.visit([&](async_scheduler &s) { // under the handle's lock, then pub_mu_: nothing posted
        got = s.published_rows();
      });
      take(std::move(got), g);
    }
  }
  // Outside every visit (the directory's shard mutex is a leaf): one row per pid the directory
  // still has in a group but `except` (a reaped one is gone, a moved-away one names no group),
  // from the group it places the pid in, else (mid-move, its target's row not read) from the
  // lowest group id that has one; of two reads of one group, the second.
  std::stable_sort(rows.begin(), rows.end(),
                   [](const found &a, const found &b) { return a.row.pid < b.row.pid; });
  for (auto at = rows.begin(); at != rows.end();) {
    const auto end = std::find_if(at, rows.end(),
                                  [pid = at->row.pid](const found &f) { return f.row.pid != pid; });
    const std::optional<directory_entry> e = directory_.find(at->row.pid);
    if (e && e->group && !(except && e->group == self)) {
      const found *pick = &*at;
      for (auto f = std::next(at); f != end; ++f) {
        const bool placed = f->group == e->group, pick_placed = pick->group == e->group;
        if (placed != pick_placed ? placed : f->group.id() <= pick->group.id())
          pick = &*f;
      }
      out.push_back(pick->row);
    }
    at = end;
  }
  return out;
}

// --- async_scheduler: the owner rule (S2b.5) ---

bool async_scheduler::control_as(const std::string &caller_owner, int pid, control_cmd::kind what) {
  if (what != control_cmd::kind::kill && what != control_cmd::kind::pause &&
      what != control_cmd::kind::resume)
    return false;
  // The local half (scheduler_base's default, read from the table rather than a process_info): a
  // caller with an owner reaches only its owner's processes; one without, every process.
  if (const process *p = procs_.find(pid)) {
    // Stage M (MC.8): the copy left here of a family that moved away (killed, not yet reaped) is
    // not the process: a control from its owner goes where it went.
    if (is_finished(p->status) && router_ && !caller_owner.empty())
      if (const std::optional<directory_entry> e = router_->directory().find(pid);
          e && e->moved && e->owner == caller_owner) {
        control_cmd cmd;
        cmd.what = what;
        return router_->forward_moved_away(*e, cmd);
      }
    if (!caller_owner.empty() && p->owner != caller_owner)
      return false;
    if (what == control_cmd::kind::kill)
      return kill(pid);
    return what == control_cmd::kind::pause ? pause(pid) : resume(pid);
  }
  // The directory's half (S2-Q8): a pid in another group of the caller's own, non-empty, owner is
  // posted there, and "requested" is #t. Owner "" has no rights across groups (S2-Q7).
  if (caller_owner.empty() || !router_)
    return false;
  const std::optional<directory_entry> e = router_->directory().find(pid);
  if (!e || e->owner != caller_owner)
    return false;
  control_cmd cmd;
  cmd.what = what;
  // Stage M (MC.8): a pid whose family moved to another host goes to the host's forwarder, and
  // "requested" is what it answers (#f with none set).
  if (e->moved)
    return router_->forward_moved_away(*e, cmd);
  // Stage 3 (R3-mid C-3): the directory names this group for a pid its table lacks while the pid
  // is on its way in (an adopt or a spawn entry queued here): the command queues behind it.
  if (e->group == route_self_)
    return post_control(pid, std::move(cmd));
  std::optional<directory_entry> moved; // the family moved away between the directory's reads
  if (post_to_directory(router_->directory(), pid, cmd, &moved))
    return true;
  return moved && moved->owner == caller_owner && router_->forward_moved_away(*moved, cmd);
}

// --- async_scheduler: published info (S2b.3; S2-Q9) ---

namespace {
constexpr auto kCounterRefresh = std::chrono::milliseconds(100); // S2-Q9's counter lag

const published_process *row_of(const std::vector<published_process> &rows, int pid) {
  const auto it = std::lower_bound(rows.begin(), rows.end(), pid,
                                   [](const published_process &r, int p) { return r.pid < p; });
  return it != rows.end() && it->pid == pid ? &*it : nullptr;
}

bool holds_locks(const process &p) { return p.locks && !p.locks->holds.empty(); }

// `shown` is `key` as a row shows it: absolute, with a leading '/'.
bool same_key(const std::string &shown, const std::string &key) {
  return shown.size() == key.size() + 1 && shown[0] == '/' &&
         shown.compare(1, key.size(), key) == 0;
}

// Whether a process's lock holds differ from its row's. A hold taken or dropped without a wait
// changes no status, so it does not move the table's generation, and lock_home's paths are
// frozen (L1's speed work): the publisher compares the mirrors with the rows instead. Only the
// holders' keys are compared; a row that showed holds of a process that now has none is found by
// count (every holder's row matched, so the counts differ).
bool holds_moved(const detail::process_table &procs, const std::vector<published_process> &rows) {
  std::size_t holders = 0;
  for (const auto &[pid, p] : procs.all()) {
    if (!holds_locks(*p))
      continue;
    ++holders;
    const published_process *row = row_of(rows, pid);
    if (!row)
      return true;
    std::size_t i = 0;
    for (const detail::mhold &h : p->locks->holds)
      for (const detail::lock_node *n : h.keys) {
        if (i >= row->locks_held.size() || !same_key(row->locks_held[i], n->key))
          return true;
        ++i;
      }
    if (i != row->locks_held.size())
      return true;
  }
  const auto shown = static_cast<std::size_t>(std::count_if(
      rows.begin(), rows.end(), [](const published_process &r) { return !r.locks_held.empty(); }));
  return shown != holders;
}
} // namespace

published_process async_scheduler::make_row(const process &p, clock::time_point now) const {
  published_process r;
  r.pid = p.pid;
  r.name = p.name;
  r.owner = p.owner;
  r.uid = p.uid;
  r.scope = process_scope(p.root_path, p.owner_root);
  r.parent_pid = p.parent_pid;
  r.status = p.status;
  r.base_priority = p.priority;
  // As get-priority and inspect report it: under round_robin the base (design 7.1).
  r.effective_priority =
      policy_ == scheduling_policy::round_robin ? p.priority : p.effective_priority();
  r.floor = detail::floor_of(p);
  r.policy = policy_;
  r.floor_explicit = p.priority_floor_explicit;
  if (holds_locks(p))
    for (const detail::mhold &h : p.locks->holds)
      for (const detail::lock_node *n : h.keys)
        r.locks_held.push_back("/" + n->key);
  // process_info::waiting_on, as make_info reads it.
  if (p.status == process_status::waiting) {
    if (p.lock_waiting)
      r.waits_on = "lock /" + detail::lock_home::waiting_key(p);
    else if (p.recv_path)
      r.waits_on = detail::is_send_wait_key(*p.recv_path) // IO-1: a sender parked on a full key
                       ? "send " + p.recv_path->substr(0, p.recv_path->size() - 5)
                       : "msg " + *p.recv_path;
    else if (p.wake_time)
      r.waits_on = "sleep";
    else if (p.awaiting_frame)
      r.waits_on = "frame";
  }
  r.steps = p.step_count();
  r.run_seconds = p.elapsed_time(now);
  r.memory = mem_tracker_.current_bytes(p.pid);
  // As make_info reads them (S2c: the coordinator's peers get them, R2b SF-3).
  r.gid = p.gid;
  r.peak_memory = mem_tracker_.peak_bytes(p.pid);
  r.max_memory = p.max_memory;
  r.max_time = p.max_time;
  r.message_count = p.message_count;
  r.max_messages = p.max_messages;
  if (!handles_.empty())
    r.os = handles_.of(p.pid);
  return r;
}

void async_scheduler::publish_info() {
  if (!router_)
    return;
  // The summary: the run report when this run loop computed it (a wake notifier is installed),
  // else the table's own.
  bool runnable = false;
  std::optional<int> best;
  clock::time_point next = clock::time_point::max();
  if (wakeup_->has_notifier()) {
    runnable = run_report_.runnable;
    best = run_report_.best_runnable;
    next = run_report_.next_deadline;
  } else {
    runnable = has_runnable();
    best = procs_.best_runnable();
    if (procs_.timed_count() > 0)
      next = procs_.next_timer().value_or(clock::time_point::max());
  }

  // The rows: rebuilt when the generation moved (or a hold did), else their counters refreshed at
  // most every 100 ms. The end of the run loop's last step is "now" when there was one.
  const clock::time_point now = chain_valid_ ? chain_now_ : clock::now();
  const std::uint64_t generation = procs_.generation();
  const bool rebuild = generation != pub_generation_ || (home_ && holds_moved(procs_, pub_rows_));
  try {
    if (rebuild) {
      std::vector<published_process> rows;
      rows.reserve(procs_.size());
      int live = 0;
      for (const auto &[pid, pp] : procs_.all()) {
        if (!is_finished(pp->status))
          ++live;
        rows.push_back(make_row(*pp, now));
      }
      std::sort(
          rows.begin(), rows.end(),
          [](const published_process &a, const published_process &b) { return a.pid < b.pid; });
      {
        std::lock_guard<std::mutex> lock(pub_mu_);
        pub_rows_.swap(rows); // the old rows go outside the lock
        // Stage 3 (R3-mid S-3): an arriving process's row goes once these rows have it.
        if (pub_arriving_count_.load(std::memory_order_relaxed) != 0) {
          for (auto it = pub_arriving_.begin(); it != pub_arriving_.end();)
            it = row_of(pub_rows_, it->first) ? pub_arriving_.erase(it) : std::next(it);
          pub_arriving_count_.store(pub_arriving_.size(), std::memory_order_relaxed);
        }
      }
      pub_generation_ = generation;
      pub_refreshed_ = now;
      pub_processes_.store(live, std::memory_order_relaxed);
    } else if (!pub_rows_.empty() && now - pub_refreshed_ >= kCounterRefresh) {
      std::lock_guard<std::mutex> lock(pub_mu_);
      for (published_process &r : pub_rows_)
        if (const process *p = procs_.find(r.pid)) {
          r.steps = p->step_count();
          r.run_seconds = p->elapsed_time(now);
          r.memory = mem_tracker_.current_bytes(r.pid);
          // A running process's sends and peak move no generation (F1's request (a)).
          r.peak_memory = mem_tracker_.peak_bytes(r.pid);
          r.message_count = p->message_count;
        }
      pub_refreshed_ = now;
    }
  } catch (...) {
    // No memory for the rows: the old ones stay, and the next run loop rebuilds them.
    pub_generation_ = ~std::uint64_t{0};
  }

  publish_pending(); // S2c (MS-11)
  pub_runnable_.store(runnable, std::memory_order_relaxed);
  pub_deadline_.store(next.time_since_epoch().count(), std::memory_order_relaxed);
  pub_best_.store(best.value_or(std::numeric_limits<int>::min()), std::memory_order_relaxed);
  pub_count_.fetch_add(1, std::memory_order_release); // last: a reader that sees it sees the rest
}

async_scheduler::published_summary async_scheduler::published() const noexcept {
  published_summary s;
  s.publishes = pub_count_.load(std::memory_order_acquire);
  if (s.publishes == 0)
    return s;
  s.runnable = pub_runnable_.load(std::memory_order_relaxed);
  s.next_deadline =
      clock::time_point(clock::duration(pub_deadline_.load(std::memory_order_relaxed)));
  const int best = pub_best_.load(std::memory_order_relaxed);
  if (best != std::numeric_limits<int>::min())
    s.best_runnable = best;
  s.processes = pub_processes_.load(std::memory_order_relaxed);
  return s;
}

std::optional<published_process> async_scheduler::published_info(int pid) const {
  std::lock_guard<std::mutex> lock(pub_mu_);
  // Stage 3 (R3-mid S-3): a process a move posted here, until this scheduler publishes it. First:
  // a row left from an earlier stay here (this group idle since it moved away) is older (R3a).
  if (pub_arriving_count_.load(std::memory_order_relaxed) != 0)
    if (const auto it = pub_arriving_.find(pid); it != pub_arriving_.end())
      return it->second;
  if (const published_process *r = row_of(pub_rows_, pid))
    return *r;
  return std::nullopt;
}

void async_scheduler::drop_arriving(int pid) noexcept {
  if (pub_arriving_count_.load(std::memory_order_relaxed) == 0)
    return;
  std::lock_guard<std::mutex> lock(pub_mu_);
  pub_arriving_.erase(pid);
  pub_arriving_count_.store(pub_arriving_.size(), std::memory_order_relaxed);
}

std::vector<published_process> async_scheduler::published_rows() const {
  std::lock_guard<std::mutex> lock(pub_mu_);
  if (pub_arriving_count_.load(std::memory_order_relaxed) == 0)
    return pub_rows_;
  // Stage 3 (R3b-2): with the processes a move posted here, as published_info has them, in pid
  // order (an arriving row in place of one left from an earlier stay).
  std::vector<published_process> rows = pub_rows_;
  for (const auto &[pid, row] : pub_arriving_) {
    const auto at = std::lower_bound(rows.begin(), rows.end(), pid,
                                     [](const published_process &r, int k) { return r.pid < k; });
    if (at != rows.end() && at->pid == pid)
      *at = row;
    else
      rows.insert(at, row);
  }
  return rows;
}

} // namespace cvc::state_exec

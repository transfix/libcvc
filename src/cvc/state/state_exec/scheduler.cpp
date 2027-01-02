#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/detail/priority.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h> // intrinsics_context (MC.7)
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/state_value_codec.h> // snapshot / restore
#include <cvc/state/state_exec/stdlib.h>
#include <iterator>
#include <optional>
#include <random>
#include <stdexcept>
#include <thread>

namespace cvc::state_exec {

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

scheduler::scheduler(scheduling_policy policy)
    : policy_(policy), evaluator_(builtins::make_default_environment()),
      procs_(policy != scheduling_policy::round_robin), idle_(std::make_shared<detail::wakeup>()) {}

void scheduler::set_cycle_registry(cycle_registry *r) {
  registry_ = r;
  evaluator_.set_cycle_registry(r);
}

void scheduler::set_random_stream(random_stream *s) {
  random_ = s;
  evaluator_.context().random = s;
}

void scheduler::set_coverage(coverage_registry *r) {
  if (!r && !coverage_shard_)
    return; // never bound: nothing to unbind (and the evaluator's context stays as it is)
  merge_coverage();
  coverage_ = r;
  if (r && !coverage_shard_)
    coverage_shard_ = std::make_unique<coverage_shard>();
  coverage_shard_->follow(r ? &r->context_source() : nullptr); // its test, if any (ACV-8)
  evaluator_.context().coverage = r ? coverage_shard_.get() : nullptr;
  parse_options_.coverage = r;
}

void scheduler::merge_coverage() {
  if (coverage_ && coverage_shard_)
    coverage_->merge(*coverage_shard_);
}

scheduler::pump_owner_scope::pump_owner_scope(scheduler &s) : s_(s), outer_() {
  // "No owner, or me" (S1-Q4), as async_scheduler's: taken from unset with acquire.
  const std::thread::id me = std::this_thread::get_id();
  std::thread::id seen{};
  while (!s_.pump_owner_.compare_exchange_weak(seen, me, std::memory_order_acquire,
                                               std::memory_order_relaxed)) {
    if (seen == me) { // nested in a scope of this thread
      outer_ = me;
      return;
    }
    if (seen != std::thread::id{})
      throw std::runtime_error(kPumpedElsewhereError);
  }
}

scheduler::pump_owner_scope::~pump_owner_scope() {
  s_.pump_owner_.store(outer_, std::memory_order_release);
}

bool scheduler::pumped_elsewhere() const noexcept {
  const std::thread::id owner = pump_owner_.load(std::memory_order_relaxed);
  return owner != std::thread::id{} && owner != std::this_thread::get_id();
}

namespace {
// S1-Q4 (td 4.1), as async_scheduler's: debug builds, or CVC_EXEC_VERIFY=1 (read as the scheduler
// is made), abort on a public mutator called while another thread pumps.
void verify_pump_owner(const scheduler &s, const char *what) {
  if (s.verifies_pump_owner() && s.pumped_elsewhere()) {
    std::fprintf(stderr, "%s: %s\n", what, kPumpedElsewhereError);
    std::abort();
  }
}

// What a posted command never applied, or whose call threw, tells its done: false (S0.0's
// contract; a query has no done). done must not throw.
void refuse_control(control_cmd &cmd) noexcept {
  if (cmd.done && cmd.what != control_cmd::kind::query)
    cmd.done(false);
}

// The start-pinned lookups' hold on a node its host keeps alive (the watch root): a non-owning
// alias, so a lookup takes no reference on it (td 4.8).
boost::shared_ptr<cvc::state> host_held(cvc::state *node) {
  return boost::shared_ptr<cvc::state>(boost::shared_ptr<cvc::state>(), node);
}
} // namespace

scheduler::~scheduler() {
  // What its processes ran, counted for the registry before anything goes; nothing counts after.
  if (coverage_shard_) {
    merge_coverage();
    evaluator_.context().coverage = nullptr;
  }
  home_.reset();
  // Commands posted and never applied: their done gets false, each counted out first. Taken under
  // the lock, so a post that returned before the destruction began is seen. A done that posts
  // again (only a done may post to a scheduler being destroyed) is queued for refusal, never
  // applied, and refused by the next round here: the refusals iterate, and never nest, however
  // often a done posts again. A done that posts again every time it is refused never ends this.
  std::vector<std::pair<int, control_cmd>> left;
  {
    std::lock_guard<std::mutex> lock(control_mutex_);
    destroying_ = true;
    left.swap(controls_);
  }
  while (!left.empty()) {
    for (auto &entry : left) {
      controls_waiting_.fetch_sub(1, std::memory_order_release);
      refuse_control(entry.second);
    }
    left.clear();
    std::lock_guard<std::mutex> lock(control_mutex_);
    left.swap(controls_);
  }
}

void scheduler::set_lock_manager(std::shared_ptr<lock_manager> mgr, lock_attach attach) {
  if (home_)
    for (const auto &[pid, p] : procs_.all())
      if (p->locks && (!p->locks->holds.empty() || p->locks->ticket))
        throw std::logic_error("set_lock_manager: process " + std::to_string(pid) +
                               " holds or waits for a lock");
  // The port shares run()'s idle wakeup (protocol 2.3), so a post ends an idle wait; a replacing
  // home gets the same one.
  // The new home is attached before the old one goes, so a refused attach (lock_attach) leaves
  // the scheduler its home and manager. Both are attached meanwhile, which a manager allows; the
  // old one is destroyed here, before any other member (protocol 5.7).
  auto home =
      std::make_unique<detail::lock_home>(std::move(mgr), lock_ops_, policy_, idle_, attach);
  home_.swap(home);
  home.reset();
}

detail::lock_home *scheduler::locks() {
  if (!home_)
    home_ = std::make_unique<detail::lock_home>(std::make_shared<lock_manager>(), lock_ops_,
                                                policy_, idle_);
  return home_.get();
}

void scheduler::close_lock_port() {
  // Never through locks(), which would make a private home to close.
  if (has_lock_home())
    home_->port()->close();
}

void scheduler::keep_lock_expiries(clock::time_point now) {
  // An expiry pass that throws (wake_due, or wait_expired: an allocation, a callback) keeps no
  // raw pointer past it, since a process may be reaped before the next pass. wake_due spent the
  // deadline of each lock waiter it listed, so one the pass had not yet timed out gets a deadline
  // due `now` and goes back on the timer heap: the next timer pass expires it the normal way,
  // whatever else is due then. A process ended meanwhile leaves the heap with its timer. Only an
  // allocation failure re-heaping one loses it (its wait then lasts until a grant or a kill).
  for (process *p : lock_expired_) {
    if (p->status != process_status::waiting || !p->lock_waiting || p->lock_deadline)
      continue;
    p->lock_deadline = now;
    try {
      procs_.update(*p);
    } catch (...) { // the pass's own exception is the one to report
    }
  }
  lock_expired_.clear();
}

void scheduler::lock_waiting_pids(std::vector<int> &out) const {
  out.clear();
  std::size_t left = procs_.lock_waiting_count();
  if (left == 0)
    return;
  // The table counts the waiters (its entry's lock_waiting) but keeps no list of them: the walk
  // stops once it has found them all.
  for (const auto &[pid, p] : procs_.all()) {
    if (!p->table.lock_waiting)
      continue;
    out.push_back(pid);
    if (--left == 0)
      break;
  }
  std::sort(out.begin(), out.end());
}

bool scheduler::lock_ops_impl::park_lock(process &p) {
  if (p.status != process_status::ready && p.status != process_status::running)
    return false;
  if (p.status == process_status::running) // close the running slice, as receive_message does
    p.accumulated_time +=
        std::chrono::duration<double>(std::chrono::steady_clock::now() - p.last_run_start).count();
  s.procs_.set_status(p, process_status::waiting); // a lock waiter; its deadline a timer
  return true;
}

void scheduler::lock_ops_impl::ready_lock_waiter(process &p) {
  s.procs_.set_status(p, process_status::ready);
}

void scheduler::lock_ops_impl::relevel(process &p) { s.procs_.update(p); }

std::size_t scheduler::lock_ops_impl::lock_expired_count() const {
  return s.procs_.lock_expired_count();
}

void scheduler::lock_ops_impl::take_lock_expired(std::vector<process *> &out) {
  s.procs_.take_lock_expired(out);
}

process *scheduler::lock_ops_impl::find_process(int pid) { return s.procs_.find(pid); }

void scheduler::lock_ops_impl::for_each_process(const std::function<void(process &)> &fn) {
  for (const auto &[pid, p] : s.procs_.all())
    fn(*p);
}

// ---------------------------------------------------------------------------
// Settings — state-tree-backed configuration
// ---------------------------------------------------------------------------

namespace detail {

std::uint64_t new_scheduler_serial() {
  std::random_device rd;
  for (;;) { // 0 is an awaitable's "no owner"
    const std::uint64_t serial = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
    if (serial != 0)
      return serial;
  }
}

bool pump_owner_verification() noexcept {
#ifdef NDEBUG
  const char *v = std::getenv("CVC_EXEC_VERIFY");
  return v && *v && *v != '0';
#else
  return true;
#endif
}
} // namespace detail

// The kernel marks (3.7): each scope takes a slot of its own, and a thread looks for its own id
// only, which only it writes, so the slots need no lock.
scheduler_base::kernel_thread_scope::kernel_thread_scope(scheduler_base *sched, bool running)
    : sched_(sched), running_(running) {
  if (!sched_)
    return;
  const std::thread::id me = std::this_thread::get_id();
  (running_ ? sched_->kernels_ : sched_->lifted_).fetch_add(1, std::memory_order_acq_rel);
  std::atomic<std::thread::id> *slots =
      running_ ? sched_->kernel_threads_ : sched_->lifted_threads_;
  const int n = running_ ? kKernelSlots : kLiftedSlots;
  for (int i = 0; i < n; ++i) {
    std::thread::id none{};
    if (slots[i].compare_exchange_strong(none, me, std::memory_order_acq_rel)) {
      slot_ = i;
      return;
    }
  }
  const std::lock_guard<std::mutex> lock(sched_->kernel_mu_);
  sched_->kernel_overflow_.emplace_back(me, running_);
  sched_->kernel_overflow_count_.fetch_add(1, std::memory_order_acq_rel);
}

scheduler_base::kernel_thread_scope::~kernel_thread_scope() {
  if (!sched_)
    return;
  if (slot_ >= 0) {
    (running_ ? sched_->kernel_threads_ : sched_->lifted_threads_)[slot_].store(
        std::thread::id{}, std::memory_order_release);
  } else {
    const std::lock_guard<std::mutex> lock(sched_->kernel_mu_);
    std::vector<std::pair<std::thread::id, bool>> &v = sched_->kernel_overflow_;
    const auto it =
        std::find(v.begin(), v.end(), std::make_pair(std::this_thread::get_id(), running_));
    if (it != v.end())
      v.erase(it);
    sched_->kernel_overflow_count_.fetch_sub(1, std::memory_order_acq_rel);
  }
  (running_ ? sched_->kernels_ : sched_->lifted_).fetch_sub(1, std::memory_order_acq_rel);
}

bool scheduler_base::kernel_runs_here() const noexcept {
  if (kernels_.load(std::memory_order_acquire) == 0)
    return false;
  const std::thread::id me = std::this_thread::get_id();
  // Whether a scope of the calling thread's is in `slots` or (running or not) the overflow list.
  const auto has = [&](const std::atomic<std::thread::id> *slots, int n, bool running) {
    for (int i = 0; i < n; ++i)
      if (slots[i].load(std::memory_order_acquire) == me)
        return true;
    if (kernel_overflow_count_.load(std::memory_order_acquire) == 0)
      return false;
    const std::lock_guard<std::mutex> lock(kernel_mu_);
    return std::find(kernel_overflow_.begin(), kernel_overflow_.end(),
                     std::make_pair(me, running)) != kernel_overflow_.end();
  };
  if (!has(kernel_threads_, kKernelSlots, true))
    return false;
  return lifted_.load(std::memory_order_acquire) == 0 || !has(lifted_threads_, kLiftedSlots, false);
}

void scheduler_base::check_not_in_kernel(const char *what) const {
  if (kernel_runs_here())
    throw std::logic_error(std::string(what) +
                           ": an async function's kernel must not use the evaluator or a "
                           "scheduler (docs/STATE_EXEC_EXCEPTIONS.md 3.7)");
}

namespace detail {

std::optional<std::string> setting_value(cvc::state &root, const std::string &path) {
  const cvc::state::state_ptr node =
      root.findDescendantShared(cvc::state::state_ptr(cvc::state::state_ptr(), &root), path);
  if (!node)
    return std::nullopt;
  return node->value();
}

void publish_setting(cvc::state &root, const std::string &path, const std::string &value) {
  // The chain below `root`, which the write emits through, let go of leaf first: a node another
  // thread unlinked meanwhile, whose last owner this is, goes after its descendants.
  struct leaf_first {
    std::vector<cvc::state::state_ptr> pins;
    ~leaf_first() {
      while (!pins.empty())
        pins.pop_back();
    }
  } chain;
  const cvc::state::state_ptr node =
      root.sharedChild(cvc::state::state_ptr(cvc::state::state_ptr(), &root), path, &chain.pins);
  node->value(value);
}

} // namespace detail

// Helper: read a size_t from a state node, returning nullopt on missing/bad.
static std::optional<std::size_t> read_size_setting(cvc::state *root, const std::string &path) {
  const std::optional<std::string> value = detail::setting_value(*root, path);
  if (!value)
    return std::nullopt;
  const std::string &v = *value;
  if (v.empty())
    return std::nullopt;
  try {
    return static_cast<std::size_t>(std::stoul(v));
  } catch (...) {
    return std::nullopt;
  }
}

void scheduler::load_settings() {
  if (!watch_root_)
    return;

  // --- max_pending_messages ---
  constexpr std::size_t fallback_max_pending = 1024;
  std::size_t effective = fallback_max_pending;

  // Global default
  if (auto v =
          read_size_setting(watch_root_, std::string(defaults_prefix) + ".max_pending_messages"))
    effective = *v;

  // Per-scheduler override
  if (!id_.empty()) {
    std::string per = std::string(sched_prefix) + "." + id_ + ".max_pending_messages";
    if (auto v = read_size_setting(watch_root_, per))
      effective = *v;
  }

  max_pending_messages = effective;

  // --- parser.* and data.* (same resolution order; see parse_options_from_state) ---
  parse_options_ = parse_options_from_state(*watch_root_, id_);
  parse_options_.coverage = coverage_; // set_coverage's, not a tree setting
  data_options_ = data_options_from_state(*watch_root_, id_);
  // --- limits.max_alloc_bytes and limits.heap_check_steps (same resolution order) ---
  max_alloc_bytes_ = max_alloc_bytes_from_state(*watch_root_, id_);
  heap_options_ = heap_options_from_state(*watch_root_, id_);

  // Publish effective values to per-scheduler subtree
  if (!id_.empty()) {
    std::string base = std::string(sched_prefix) + "." + id_;
    cvc::state &root = *watch_root_;
    detail::publish_setting(root, base + ".max_pending_messages",
                            std::to_string(max_pending_messages));
    detail::publish_setting(root, base + ".parser.max_depth",
                            std::to_string(parse_options_.max_depth));
    detail::publish_setting(root, base + ".parser.step_tokens",
                            std::to_string(parse_options_.step_tokens));
    detail::publish_setting(root, base + ".data.step_nodes",
                            std::to_string(data_options_.step_nodes));
    detail::publish_setting(root, base + ".limits.max_alloc_bytes",
                            std::to_string(max_alloc_bytes_));
    detail::publish_setting(root, base + ".limits.heap_check_steps",
                            std::to_string(heap_options_.check_steps));
    // Read live at every charge; this publishes what it is now.
    const double rate = async_steps_per_cpu_ms_from_state(root, id_);
    publish_async_steps_per_cpu_ms(root, id_, rate);
    published_rate_ = rate;
    detail::publish_setting(root, base + ".policy",
                            policy_ == scheduling_policy::round_robin ? "round_robin"
                            : policy_ == scheduling_policy::priority  ? "priority"
                                                                      : "priority_rr");
  }
}

// A non-negative decimal number ("1000", "0.5", ".25"), read without the C locale's help; nullopt
// for anything else.
static std::optional<double> read_rate_setting(cvc::state *root, const std::string &path) {
  const std::optional<std::string> value = detail::setting_value(*root, path);
  if (!value)
    return std::nullopt;
  const std::string &v = *value;
  double whole = 0.0, scale = 1.0;
  bool digits = false, point = false;
  for (const char c : v) {
    if (c == '.' && !point) {
      point = true;
    } else if (c >= '0' && c <= '9') {
      digits = true;
      if (point) {
        scale /= 10.0;
        whole += scale * (c - '0');
      } else {
        whole = whole * 10.0 + (c - '0');
      }
    } else {
      return std::nullopt;
    }
  }
  return digits ? std::optional<double>(whole) : std::nullopt;
}

scheduling_policy policy_from_state(cvc::state &root, scheduling_policy fallback, bool *unknown) {
  if (unknown)
    *unknown = false;
  const std::optional<std::string> value = detail::setting_value(root, "state_exec.policy");
  if (!value)
    return fallback;
  const std::string &v = *value;
  if (v.empty())
    return fallback;
  if (v == "round_robin")
    return scheduling_policy::round_robin;
  if (v == "priority")
    return scheduling_policy::priority;
  if (v == "priority_rr")
    return scheduling_policy::priority_rr;
  if (unknown)
    *unknown = true;
  return fallback;
}

double async_steps_per_cpu_ms_from_state(cvc::state &root, const std::string &scheduler_id) {
  constexpr const char *suffix = ".limits.async_steps_per_cpu_ms";
  if (!scheduler_id.empty())
    if (auto v = read_rate_setting(&root, std::string(scheduler::sched_prefix) + "." +
                                              scheduler_id + suffix))
      return *v;
  if (auto v = read_rate_setting(&root, std::string(scheduler::defaults_prefix) + suffix))
    return *v;
  return kDefaultAsyncStepsPerCpuMs;
}

void publish_async_steps_per_cpu_ms(cvc::state &root, const std::string &scheduler_id,
                                    double rate) {
  if (scheduler_id.empty())
    return;
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.17g", rate);
  detail::publish_setting(root,
                          std::string(scheduler::sched_prefix) + "." + scheduler_id +
                              ".effective.async_steps_per_cpu_ms",
                          buf);
}

double scheduler::async_steps_per_cpu_ms(const process &proc) {
  if (proc.async_steps_per_cpu_ms)
    return *proc.async_steps_per_cpu_ms;
  if (!watch_root_)
    return kDefaultAsyncStepsPerCpuMs;
  // Read live (3.8): a change applies to the next charge. The tree is read again only once
  // something under its state_exec node changed (settings_changes), so an inline call doesn't
  // walk the tree when nothing did.
  const uint64_t seen = settings_changes_.version(watch_root_); // before the read: see below
  if (rate_valid_ && seen == rate_seen_)
    return rate_;
  const double rate = async_steps_per_cpu_ms_from_state(*watch_root_, id_);
  if (!id_.empty() && rate != published_rate_) {
    publish_async_steps_per_cpu_ms(*watch_root_, id_, rate); // moves the version: read once more
    published_rate_ = rate;
  }
  // The version from before the read: a change during it (another thread's write, or the
  // publication above) reads the tree again next time.
  rate_seen_ = seen;
  rate_valid_ = true;
  rate_ = rate;
  return rate;
}

uint64_t max_alloc_bytes_from_state(cvc::state &root, const std::string &scheduler_id,
                                    uint64_t base) {
  constexpr const char *suffix = ".limits.max_alloc_bytes";
  uint64_t effective = base;
  if (auto v = read_size_setting(&root, std::string(scheduler::defaults_prefix) + suffix))
    effective = *v;
  if (!scheduler_id.empty())
    if (auto v = read_size_setting(&root, std::string(scheduler::sched_prefix) + "." +
                                              scheduler_id + suffix))
      effective = *v;
  return effective;
}

// ---------------------------------------------------------------------------
// Process submission
// ---------------------------------------------------------------------------

int scheduler::execute(const std::string &script, const execute_options &opts) {
  check_not_in_kernel("scheduler::execute");
  verify_pump_owner(*this, "scheduler::execute");
  int pid = next_pid_++;
  process_ptr pp = make_process(); // built in place: no move of its tables
  process &proc = *pp;
  proc.pid = pid;
  proc.name = opts.name.empty() ? ("proc-" + std::to_string(pid)) : opts.name;
  proc.status = process_status::ready;
  proc.priority = opts.priority;
  proc.uid = opts.uid;
  proc.gid = opts.gid;
  proc.root_path = opts.root_path;
  proc.owner = opts.owner;
  proc.owner_root = opts.owner_root;
  proc.stdio = opts.stdio; // IO-2: null, today's path
  // The floor (design 7.2): a host's, explicit, or the submit priority; and what the process
  // keeps alive (a spawned child's context, td 4.15).
  proc.priority_floor = opts.priority_floor.value_or(opts.priority);
  proc.priority_floor_explicit = opts.priority_floor.has_value() && opts.priority_floor_explicit;
  proc.parent_pid = opts.parent_pid;
  proc.keep_alive = opts.keep_alive;
  proc.max_steps = opts.max_steps;
  proc.max_time = opts.max_time;
  proc.max_memory = opts.max_memory;
  proc.max_messages = opts.max_messages;
  proc.max_message_bytes = opts.max_message_bytes;
  if (opts.async_steps_per_cpu_ms && *opts.async_steps_per_cpu_ms >= 0.0)
    proc.async_steps_per_cpu_ms = opts.async_steps_per_cpu_ms;
  proc.max_alloc_bytes = max_alloc_bytes_;
  proc.heap_check_steps = heap_options_.check_steps;
  proc.signal_handlers = opts.signal_handlers;
  proc.on_complete = opts.on_complete;
  proc.create_time = std::chrono::steady_clock::now();
  if (opts.dialect) {
    parse_options popts = parse_options_;
    popts.dialect = *opts.dialect;
    proc.state = evaluator_.create_state(script, opts.env, popts);
  } else {
    proc.state = evaluator_.create_state(script, opts.env, parse_options_);
  }
  proc.state.data_step_nodes = data_options_.step_nodes;
  proc.state.stats.start();
  procs_.insert(std::move(pp));
  return pid;
}

int scheduler::execute(const value_t &expr, const execute_options &opts) {
  check_not_in_kernel("scheduler::execute");
  verify_pump_owner(*this, "scheduler::execute");
  int pid = next_pid_++;
  process_ptr pp = make_process(); // built in place: no move of its tables
  process &proc = *pp;
  proc.pid = pid;
  proc.name = opts.name.empty() ? ("proc-" + std::to_string(pid)) : opts.name;
  proc.status = process_status::ready;
  proc.priority = opts.priority;
  proc.uid = opts.uid;
  proc.gid = opts.gid;
  proc.root_path = opts.root_path;
  proc.owner = opts.owner;
  proc.owner_root = opts.owner_root;
  proc.stdio = opts.stdio; // IO-2: null, today's path
  // The floor (design 7.2): a host's, explicit, or the submit priority; and what the process
  // keeps alive (a spawned child's context, td 4.15).
  proc.priority_floor = opts.priority_floor.value_or(opts.priority);
  proc.priority_floor_explicit = opts.priority_floor.has_value() && opts.priority_floor_explicit;
  proc.parent_pid = opts.parent_pid;
  proc.keep_alive = opts.keep_alive;
  proc.max_steps = opts.max_steps;
  proc.max_time = opts.max_time;
  proc.max_memory = opts.max_memory;
  proc.max_messages = opts.max_messages;
  proc.max_message_bytes = opts.max_message_bytes;
  if (opts.async_steps_per_cpu_ms && *opts.async_steps_per_cpu_ms >= 0.0)
    proc.async_steps_per_cpu_ms = opts.async_steps_per_cpu_ms;
  proc.max_alloc_bytes = max_alloc_bytes_;
  proc.heap_check_steps = heap_options_.check_steps;
  proc.signal_handlers = opts.signal_handlers;
  proc.on_complete = opts.on_complete;
  proc.create_time = std::chrono::steady_clock::now();
  proc.state = evaluator_.create_state(expr, opts.env);
  proc.state.data_step_nodes = data_options_.step_nodes;
  proc.state.stats.start();
  procs_.insert(std::move(pp));
  return pid;
}

// ---------------------------------------------------------------------------
// Process selection
// ---------------------------------------------------------------------------

// The pick is what it always was: the runnable processes in pid order, indexed by rr_index_
// (round robin), the lowest pid of the best priority (priority), or rr_index_ among the best
// priority's (priority_rr); the run queue finds it without scanning (process_table).
const process_ptr *scheduler::select_process() {
  if (policy_ == scheduling_policy::priority)
    return procs_.pick_first();
  return procs_.pick_round_robin(rr_index_);
}

// ---------------------------------------------------------------------------
// Step execution
// ---------------------------------------------------------------------------

scheduler::clock::time_point scheduler::now_for_step() {
  if (!chain_valid_) {
    chain_now_ = clock::now();
    chain_cpu_ = -1.0;
    chain_valid_ = true;
  }
  return chain_now_;
}

void scheduler::execute_process_step(const process_ptr &pp) {
  process &proc = *pp;
  // Between steps: free the reference cycles programs leaked, once enough piled up (heap.h).
  // Checked every 64 steps: the check reads the registry's counters. The registry is the one its
  // evaluation context has: the one it was given (S1.1), else its evaluator's own.
  exec_context &ctx = evaluator_.context();
  ctx.parkable = true; // its steps are its processes': a native call may park one
  if ((++cycle_check_ & 63) == 0 && cycle_collection_due(*ctx.registry)) {
    collect_cycles(*ctx.registry);
    chain_valid_ = false;
  }

  // Track which process is currently executing so intrinsics can query it.
  current_pid_ = proc.pid;
  current_proc_ = &pp;
  // Ensure current_pid_ is reset even on early returns.
  struct guard {
    int &pid;
    const process_ptr *&pp;
    ~guard() {
      pid = -1;
      pp = nullptr;
    }
  } reset_guard{current_pid_, current_proc_};
  // Once this step is over, a process it finished lets go of what it evaluated with.
  struct release_guard {
    process &p;
    ~release_guard() {
      if (is_finished(p.status))
        p.release_state();
    }
  } release_dead{proc};

  // A process still reading its script (parser.step_tokens) takes signals and watch events once
  // the script is read: their handlers run on the evaluation stack, which doesn't exist yet. One
  // in the middle of deep-data work (data.step_nodes) takes them once that is done: the work's
  // call frame waits on top of the stack.
  const bool can_interrupt = !proc.in_signal_handler && !proc.in_watch_handler &&
                             !proc.state.reading && !proc.state.data_work;

  // 1. Handle pending signals first
  if (!proc.pending_signals.empty() && can_interrupt) {
    chain_valid_ = false; // it copies the stack: not the next step's time
    handle_signal(proc);
    return; // Signal setup counts as a step
  }

  // 1b. Handle pending watch events
  if (!proc.pending_watch_events.empty() && can_interrupt) {
    chain_valid_ = false;
    handle_watch_event(proc);
    return;
  }

  // 2. Mark as running and track timing. Inside run() a step starts from the reading the step
  // before it ended at, when nothing ran in between but the loop picking this process: one clock
  // read a step. Every time budget of the step is computed from that one reading.
  procs_.set_status(proc, process_status::running);
  const clock::time_point start = now_for_step();
  const double chained_cpu = chain_cpu_;
  chain_valid_ = false; // until this step ends plainly
  proc.last_run_start = start;
  // Async calls run inline in the step (3.5) and are charged as calls (3.8), not as the step.
  proc.step_async_wall = 0.0;
  proc.step_async_cpu = 0.0;

  // 3. Execute one evaluation step, bounded by the process's remaining time budget.
  // A single step may enter an uncapped nested evaluator (a defclass method body) or a
  // long-running builtin (collect, a generator drive) whose INTERNAL loop the scheduler's
  // between-steps max_time check (checked only after step() returns) cannot see. Arming the
  // cooperative deadline for this step lets that inner work abort at the budget too — the
  // same guarantee the read-lane's run() already has. max_time <= 0 means unlimited (nullopt).
  eval_deadline_guard step_deadline(ctx, proc.time_left(start), start);
  // Bound what one native call in this step may allocate: limits.max_alloc_bytes, tightened to
  // what is left of max_memory (its state-tree writes plus its measured heap share).
  // With no budget and the default cap, an armed guard would change nothing (the default applies
  // unarmed), so it is armed only when it does.
  std::optional<eval_alloc_guard> step_alloc;
  if (proc.max_memory > 0 || proc.max_alloc_bytes != kDefaultMaxAllocBytes)
    step_alloc.emplace(
        ctx, proc.alloc_limit(
                 proc.max_memory > 0 ? mem_tracker_.current_bytes(proc.pid) + proc.heap_bytes : 0));
  const bool charge_cpu = proc.charges_cpu_time(start);
  const double cpu0 = charge_cpu ? (chained_cpu >= 0.0 ? chained_cpu : thread_cpu_seconds()) : 0.0;
  bool done = false;
  try {
    done = evaluator_.step(proc.state, ctx);
  } catch (const evaluation_timeout &e) {
    // The step's deadline cut a long loop inside it (a data job, a generator, a stdlib call):
    // the process ran out of time, as the between-steps check below would find. A deadline
    // armed outside this scheduler is its caller's, so that one propagates like other errors.
    // A parked sender's wait that outlived its time limit ends it the same way (IO-1).
    if (!step_deadline.expired() && !dynamic_cast<const wait_time_limit_exceeded *>(&e))
      throw;
    proc.accumulated_time +=
        std::chrono::duration<double>(std::chrono::steady_clock::now() - proc.last_run_start)
            .count();
    kill_process(proc, "time_limit_exceeded");
    return;
  } catch (const std::exception &e) {
    // A signal or watch handler's uncaught exception is raised in the program where the handler
    // interrupted it (docs/STATE_EXEC_EXCEPTIONS.md 2.4), for the program's own try to catch.
    bool caught_in_program = false;
    if ((proc.in_signal_handler || proc.in_watch_handler) && proc.state.uncaught) {
      value_t exc = std::move(*proc.state.uncaught);
      proc.state.uncaught.reset();
      restore_from_signal(proc);
      evaluator_.raise(proc.state, std::move(exc));
      caught_in_program = !proc.state.uncaught;
    }
    if (!caught_in_program) {
      // An exception the program didn't catch ends it `failed`, with the exception kept for the
      // host (docs/STATE_EXEC_EXCEPTIONS.md 2.6); run() goes on with the other processes. An
      // error that isn't the program's (a syntax error found while reading it) propagates.
      if (!proc.state.uncaught)
        throw;
      proc.accumulated_time +=
          std::chrono::duration<double>(std::chrono::steady_clock::now() - proc.last_run_start)
              .count();
      const auto *thrown = dynamic_cast<const dsl_exception *>(&e);
      fail_process(proc, *proc.state.uncaught, thrown ? thrown->original() : nullptr);
      return;
    }
    done = proc.state.done;
  }

  // 4. Accumulate running time, and charge it to what the step was spent on
  const clock::time_point now = clock::now();
  if (home_)
    home_->store_progress(now); // the home's last_progress, read by blocking_sinks (design 8.4)
  const double step_seconds = std::chrono::duration<double>(now - start).count();
  proc.accumulated_time += step_seconds;
  proc.state.stats.add_step_time(step_seconds - proc.step_async_wall);
  double cpu1 = -1.0;
  if (charge_cpu) {
    cpu1 = thread_cpu_seconds();
    proc.charge_cpu_time(std::max(0.0, cpu1 - cpu0 - proc.step_async_cpu));
  }
  // Heap accounting: take a finished measurement, start the next when due (heap.h).
  if (proc.measures_heap() || proc.state.heap_measured)
    heap_after_step(proc, step_alloc ? step_alloc->allocated() : 0,
                    mem_tracker_.current_bytes(proc.pid));

  // 5. Check if signal/watch handler just finished
  if ((proc.in_signal_handler || proc.in_watch_handler) && proc.state.done) {
    restore_from_signal(proc);
    // Don't check done — we restored original evaluation
    procs_.set_status(proc, process_status::ready);
    check_limits(proc, now);
    return;
  }

  // 6. Check resource limits
  check_limits(proc, now);
  if (proc.status == process_status::killed)
    return;

  // 7. Check completion
  if (done) {
    terminate_process(proc, proc.state.result); // runs on_complete: not the next step's time
  } else {
    if (proc.status == process_status::running) {
      // Only reset to ready if the intrinsic didn't change the status
      // (e.g. sleep or msg-recv set it to waiting).
      procs_.set_status(proc, process_status::ready);
    }
    chain_now_ = now;
    chain_cpu_ = cpu1;
    chain_valid_ = true;
  }
}

int scheduler::step() {
  chain_valid_ = false; // called from outside a run: what ran since the last step is no step's
  return step_once();
}

int scheduler::step_once() {
  check_not_in_kernel("scheduler::step");
  // Posts from other homes' threads (wakes, relevels), between steps (protocol 5.9).
  if (home_ && home_->port_pending()) {
    home_->drain_port();
    chain_valid_ = false; // the posts are no step's time
  }
  // Commands posted from other threads (post_control), between steps.
  if (controls_waiting_.load(std::memory_order_acquire) != 0)
    apply_controls();
  // Wake sleeping processes (and timed waits) whose deadline has passed; time out the lock waits
  // whose deadline passed (a program with no timer pays nothing for them).
  if (procs_.timed_count() > 0) {
    const clock::time_point now = now_for_step();
    if (procs_.timer_due(now)) {
      try {
        if (procs_.wake_due(now, &lock_expired_) > 0) {
          chain_valid_ = false; // the wakes are no step's time
          if (!lock_expired_.empty() && home_)
            home_->wait_expired(lock_expired_);
        }
      } catch (...) {
        keep_lock_expiries(now);
        throw;
      }
      lock_expired_.clear();
    }
  }

  // Check for value changes on watched state paths.
  poll_watches();

  const process_ptr *pp = select_process();
  if (!pp)
    return 0;
  // A process its own on_complete reaped goes once its step is over, however the step ends.
  struct reap_guard {
    detail::process_table &procs;
    int &pid;
    ~reap_guard() {
      if (pid >= 0) {
        procs.erase(pid);
        pid = -1;
      }
    }
  } reap_deferred{procs_, reap_after_step_};
  execute_process_step(*pp);
  ++total_steps_;
  return 1;
}

std::unordered_map<int, value_t> scheduler::run(std::optional<uint64_t> max_steps,
                                                std::optional<double> max_time) {
  run_steps(max_steps, max_time);
  return get_results();
}

uint64_t scheduler::run_steps(std::optional<uint64_t> max_steps, std::optional<double> max_time) {
  // A stop() from before this run is discarded. The clear comes before the release that
  // publishes the run, so a stop() made once is_running() reads true is seen (td B17).
  stop_requested_.store(false, std::memory_order_relaxed);
  running_.store(true, std::memory_order_release);
  chain_valid_ = false;
  // However the run ends (a step's exception too: a throwing on_complete), it is over.
  struct run_end {
    std::atomic<bool> &running;
    bool &chain_valid;
    ~run_end() {
      running.store(false, std::memory_order_release);
      chain_valid = false;
    }
  } end_of_run{running_, chain_valid_};
  uint64_t steps = 0; // the loop's iterations, idle ones included (max_steps counts them)
  uint64_t taken = 0; // the process steps among them
  // max_time is a time_budget: the run's own time, not time its thread spent descheduled.
  std::optional<time_budget> budget;
  if (max_time) {
    budget.emplace(*max_time);
    budget->start();
  }

  // The flag is read with acquire, here and in idle_wait: a run that ends on stop() returns to an
  // owner that may destroy the scheduler at once, and the acquire puts stop()'s store before that.
  while (!stop_requested_.load(std::memory_order_acquire)) {
    // Commands posted from other threads first (S0.7): a resume may make the only process
    // runnable, and a kill may end the last one.
    if (controls_waiting_.load(std::memory_order_acquire) != 0)
      apply_controls();
    if (!has_runnable())
      break;
    if (max_steps && steps >= *max_steps)
      break;
    if (budget && budget->spent(now_for_step()))
      break;
    const int stepped = step_once();
    ++steps;
    if (stepped != 0) {
      ++taken;
      continue;
    }
    if (!idle_wait(max_steps, steps, budget ? &*budget : nullptr))
      break;
  }
  return taken;
}

bool scheduler::idle_wait(std::optional<uint64_t> max_steps, uint64_t &steps, time_budget *budget) {
  // Nothing is ready: only sleepers and processes waiting for messages or locks are left
  // (has_runnable).
  // run() used to spin here, each idle iteration one of max_steps, until a deadline passed or
  // its budgets ran out. It waits instead, burning no CPU, and keeps both budgets as the spin
  // spent them: the wait is charged to max_time as run time (time_budget::charge_wait), and to
  // max_steps at kIdleStepSeconds an iteration, about what a spinning one took. So a run whose
  // step budget would have run out before the next deadline (a host pumping run(N) for a
  // frame) returns at once, as the spin did a few microseconds later, and one with steps to
  // spare (a bounded run to completion) waits for the sleeper, as the spin did.
  constexpr double kIdleStepSeconds = 100e-9;
  chain_valid_ = false;
  const clock::time_point now = clock::now();
  const std::optional<clock::time_point> next = procs_.next_timer();
  const uint64_t steps_left = max_steps ? *max_steps - std::min(steps, *max_steps) : 0;
  clock::time_point until = next ? *next : clock::time_point::max();
  if (budget) {
    budget->stop(); // what is left of it, as of now
    until = std::min(until, detail::time_after(now, budget->remaining()));
  }
  // The step budget runs out first (or only message or lock waiters without a time limit are
  // left, whom nothing in this run can be counted on to wake): what spinning through it would
  // come to. A lock waiter's posted wake is applied by the next run (design 6.1, 8.7).
  if (max_steps && (!next || detail::time_after(now, static_cast<double>(steps_left) *
                                                         kIdleStepSeconds) < until)) {
    if (budget)
      budget->start(now);
    return false;
  }
  // stop() may come meanwhile, from another thread: it notifies the wait, and the flag is also
  // checked every 10 ms. A sleeper's or a timed wait's deadline is waited for precisely, the
  // budget's end need not be. A post to the lock port (another home's wake or relevel) or to
  // post_control ends the wait: each is tested before each slice, and its notify() ends the slice
  // it lands in (protocol 2.3, 5.9; td 4.12).
  constexpr auto kStopCheck = std::chrono::milliseconds(10);
  const bool for_timer = next && *next == until;
  const auto posted = [this] {
    return controls_waiting_.load(std::memory_order_acquire) != 0 ||
           (home_ && home_->port_pending());
  };
  for (clock::time_point t = now;
       !stop_requested_.load(std::memory_order_acquire) && t < until && !posted();
       t = clock::now()) {
    const clock::time_point slice = until - t > kStopCheck ? t + kStopCheck : until;
    idle_->wait_until(slice, for_timer && slice == until);
  }
  const clock::time_point end = clock::now();
  const double waited = std::chrono::duration<double>(end - now).count();
  if (budget) {
    budget->charge_wait(waited);
    budget->start(end); // the loop's next check finds it spent if the wait used it up
  }
  if (max_steps && steps_left > 1)
    steps += std::min(static_cast<uint64_t>(waited / kIdleStepSeconds), steps_left - 1);
  // Only message or lock waiters: the budget ran out or stop() came, unless a post ended the wait
  // (run()'s loop then applies it).
  return next.has_value() || posted();
}

void scheduler::stop() {
  // Any thread. The notify ends an idle wait at once (td 4.12); the wait's 10 ms slices are left
  // as a fallback. The wakeup is held here before the store: once a run sees the flag it may
  // return, and its owner destroy the scheduler, while this call still notifies.
  const std::shared_ptr<detail::wakeup> idle = idle_;
  stop_requested_.store(true, std::memory_order_release);
  idle->notify();
}

bool scheduler::has_runnable() const {
  // Ready or running, or waiting with a wake_time (a sleeper becomes runnable at its deadline),
  // or waiting for a message (it becomes runnable when one arrives), or for a lock (when it is
  // granted or its deadline passes; design 8.7).
  return procs_.runnable_count() > 0 || procs_.sleeping_count() > 0 ||
         procs_.receiving_count() > 0 || procs_.lock_waiting_count() > 0;
}

void scheduler::queue_watch_event(int pid, process::watch_event evt) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return;
  it->second->pending_watch_events.push_back(std::move(evt));
}

void scheduler::register_watch_handler(int pid, int watch_id, value_t handler,
                                       const std::string &path) {
  register_watch_handler(pid, watch_id, std::move(handler), path, nullptr);
}

void scheduler::register_watch_handler(int pid, int watch_id, value_t handler,
                                       const std::string &path,
                                       boost::shared_ptr<cvc::state> root) {
  verify_pump_owner(*this, "scheduler::register_watch_handler");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return;
  // Capture current value so the first change can be detected by polling. The path resolves
  // under the watch's own root when it has one (td 4.8), else under the watch root.
  std::string initial;
  // Start-pinned: the entry holds its root, the host the watch root.
  if (const boost::shared_ptr<cvc::state> under = root ? root : host_held(watch_root_))
    if (const boost::shared_ptr<cvc::state> node = under->findDescendantShared(under, path))
      initial = node->value();
  it->second->watch_handlers[watch_id] = {std::move(handler), path, initial, std::move(root)};
  procs_.update(*it->second);
  watch_roots_.invalidate();
}

void scheduler::unregister_watch_handler(int pid, int watch_id) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return;
  it->second->watch_handlers.erase(watch_id);
  procs_.update(*it->second);
  watch_roots_.invalidate();
}

void scheduler::set_watch_root(cvc::state *root) { set_watch_root(root, nullptr); }

void scheduler::set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) {
  verify_pump_owner(*this, "scheduler::set_watch_root");
  if (root != watch_root_) {
    if (tree_changes_.root())
      tree_changes_.watch(root); // counted afresh (a new root counts as a change)
    settings_changes_.clear();   // the node it holds is the old root's
    rate_valid_ = false;
    watch_roots_.invalidate(); // an entry whose root this is now counts under it
  }
  watch_root_ = root;
  // A host keeps its root alive; one a step gave is kept here (R0-mid). The old hold goes last,
  // once nothing is connected to what it held.
  watch_root_pin_.swap(pin);
}

// ---------------------------------------------------------------------------
// Watch polling — replaces boost::signals2 for cross-platform reliability
// ---------------------------------------------------------------------------

void scheduler::poll_watches() {
  // Only the processes with watches, and only the watches under a root whose tree changed since
  // the last poll (a write anywhere under it counts: tree_changes). A watch resolves under its
  // own root (a chrooted context's) or the watch root, and each root is counted on its own
  // (td 4.8, S0.5). A value the poll finds changed queues a watch event, as it always did.
  const std::vector<process *> &watchers = procs_.watchers();
  if (watchers.empty()) {
    if (tree_changes_.root() || !watch_roots_.empty()) {
      tree_changes_.watch(nullptr); // no slot on the tree while nothing watches it
      watch_roots_.clear();
      chain_valid_ = false;
    }
    return;
  }
  if (watch_roots_.sync(watchers, watch_root_))
    chain_valid_ = false; // connecting is no step's time
  cvc::state *const counted = watch_roots_.uses_main() ? watch_root_ : nullptr;
  if (tree_changes_.root() != counted) {
    tree_changes_.watch(counted);
    watch_seen_ = tree_changes_.count() - 1; // poll once now: changes before it weren't counted
    chain_valid_ = false;                    // connecting is no step's time
  }
  bool main_moved = false;
  if (counted) {
    const uint64_t seen = tree_changes_.count();
    main_moved = seen != watch_seen_;
    watch_seen_ = seen;
  }
  const bool roots_moved = watch_roots_.poll();
  if (!main_moved && !roots_moved)
    return;
  chain_valid_ = false; // the reads below are no step's time
  const boost::shared_ptr<cvc::state> held_root = host_held(watch_root_);
  for (process *proc : watchers) {
    for (auto &[wid, entry] : proc->watch_handlers) {
      cvc::state *const root = entry.root ? entry.root.get() : watch_root_;
      if (!root || !(root == watch_root_ ? main_moved : watch_roots_.moved(root)))
        continue;
      ++watch_polls_;
      // Pinned while it is read: another thread may delete it meanwhile (td 4.8). The lookup is
      // start-pinned: the entry holds its own root, the host the watch root, so it takes no
      // reference on the root.
      const boost::shared_ptr<cvc::state> &start = entry.root ? entry.root : held_root;
      const boost::shared_ptr<cvc::state> node = start->findDescendantShared(start, entry.path);
      if (!node)
        continue;
      std::string cur = node->value();
      if (cur != entry.last_value) {
        entry.last_value = cur;
        proc->pending_watch_events.push_back({wid});
      }
    }
  }
}

// ---------------------------------------------------------------------------
// detail::watch_roots
// ---------------------------------------------------------------------------

namespace detail {

bool watch_roots::sync(const std::vector<process *> &watchers, const cvc::state *watch_root) {
  // The entries change only through register/unregister (invalidate()) or a watching process
  // ending, which leaves the watchers: anything else finds nothing to do here.
  if (!stale_ && watchers.size() == watchers_)
    return false;
  stale_ = false;
  watchers_ = watchers.size();
  uses_main_ = false;
  bool changed = false;
  for (auto &[node, s] : slots_)
    s->used = false;
  for (const process *proc : watchers) {
    for (const auto &[wid, entry] : proc->watch_handlers) {
      if (!entry.root || entry.root.get() == watch_root) {
        uses_main_ = true;
        continue;
      }
      std::unique_ptr<slot> &s = slots_[entry.root.get()];
      if (!s) {
        s = std::make_unique<slot>();
        s->root = entry.root;
        s->changes.watch(entry.root.get());
        s->seen = s->changes.count() - 1; // read once now: changes before it weren't counted
        changed = true;
      }
      s->used = true;
    }
  }
  for (auto it = slots_.begin(); it != slots_.end();) {
    if (it->second->used) {
      ++it;
    } else {
      it = slots_.erase(it); // the last entry under it went: so does its counter
      changed = true;
    }
  }
  return changed;
}

bool watch_roots::poll() {
  bool any = false;
  for (auto &[node, s] : slots_) {
    const uint64_t seen = s->changes.count();
    s->moved = seen != s->seen;
    s->seen = seen;
    any = any || s->moved;
  }
  return any;
}

bool watch_roots::moved(const cvc::state *root) const {
  const auto it = slots_.find(root);
  return it != slots_.end() && it->second->moved;
}

void watch_roots::clear() {
  slots_.clear();
  stale_ = true;
  uses_main_ = false;
  watchers_ = 0;
}

} // namespace detail

// ---------------------------------------------------------------------------
// Signal handling
// ---------------------------------------------------------------------------

void scheduler::handle_signal(process &proc) {
  if (proc.pending_signals.empty())
    return;

  std::string sig = proc.pending_signals.front();
  proc.pending_signals.erase(proc.pending_signals.begin());

  auto it = proc.signal_handlers.find(sig);
  if (it == proc.signal_handlers.end())
    return; // No handler — ignored

  // Save current evaluation state (full stack + result)
  proc.saved_stack = proc.state.stack;
  proc.saved_result = proc.state.result;
  proc.in_signal_handler = true;

  // Set up handler evaluation
  auto handler_env = environment::extend(proc.state.global_env);
  handler_env->set("__signal__", value_t(sig));

  // Replace stack with handler invocation: (handler)
  proc.state.stack.clear();
  proc.state.stack.push_back({.expr = it->second, .env = handler_env});
  proc.state.done = false;
}

void scheduler::restore_from_signal(process &proc) {
  proc.in_signal_handler = false;
  proc.in_watch_handler = false;
  if (!proc.saved_stack.empty()) {
    proc.state.stack = std::move(proc.saved_stack);
    proc.state.result = std::move(proc.saved_result);
    proc.state.done = false;
    proc.saved_stack.clear();
  } else {
    proc.state.done = true;
  }
}

void scheduler::handle_watch_event(process &proc) {
  if (proc.pending_watch_events.empty())
    return;

  auto evt = std::move(proc.pending_watch_events.front());
  proc.pending_watch_events.erase(proc.pending_watch_events.begin());

  // Look up the handler+path from the process's watch_handlers map
  auto hit = proc.watch_handlers.find(evt.watch_id);
  if (hit == proc.watch_handlers.end())
    return; // Watch was removed; discard stale event

  auto &entry = hit->second;

  // The handler must be a closure
  auto *cp = std::get_if<closure_ptr>(&entry.handler.v);
  if (!cp || !*cp)
    return;
  auto &cls = *cp;

  // Save current evaluation state (full stack + result)
  proc.saved_stack = proc.state.stack;
  proc.saved_result = proc.state.result;
  proc.in_watch_handler = true;

  // Directly apply the closure: create env extending the closure's
  // captured env with params bound.  This avoids the full
  // symbol-lookup-and-call path through the evaluator, working around
  // a SEGFAULT observed on macOS / Apple Clang.
  auto local = environment::extend(cls->env_snapshot);
  if (cls->params.size() > 0)
    local->set(cls->params[0].name, value_t(entry.path));
  if (cls->params.size() > 1)
    local->set(cls->params[1].name, value_t(std::string()));

  proc.state.stack.clear();
  if (cls->body.size() == 1) {
    proc.state.stack.push_back({.expr = cls->body[0], .env = local});
  } else {
    std::vector<value_t> begin_exprs;
    begin_exprs.reserve(1 + cls->body.size());
    begin_exprs.push_back(value_t{symbol{"begin"}});
    begin_exprs.insert(begin_exprs.end(), cls->body.begin(), cls->body.end());
    proc.state.stack.push_back({.expr = make_list(std::move(begin_exprs)), .env = local});
  }
  proc.state.done = false;
}

bool scheduler::send_signal(int pid, const std::string &signal) {
  verify_pump_owner(*this, "scheduler::send_signal");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (is_finished(proc.status))
    return false;

  if (signal == "SIGKILL") {
    kill_process(proc, "SIGKILL");
    return true;
  }

  proc.pending_signals.push_back(signal);
  return true;
}

// ---------------------------------------------------------------------------
// Resource limit checking
// ---------------------------------------------------------------------------

void scheduler::check_limits(process &proc) { check_limits(proc, clock::now()); }

void scheduler::check_limits(process &proc, clock::time_point now) {
  // max_steps
  if (proc.max_steps > 0 && proc.step_count() >= proc.max_steps) {
    kill_process(proc, "max_steps_exceeded");
    return;
  }
  // max_time
  if (proc.over_time_limit(now)) {
    kill_process(proc, "time_limit_exceeded");
    return;
  }
  // max_memory: state-tree writes plus the measured heap share (heap.h)
  if (proc.max_memory > 0 &&
      mem_tracker_.current_bytes(proc.pid) + proc.heap_bytes >= proc.max_memory) {
    kill_process(proc, "memory_limit_exceeded");
    return;
  }
  // max_messages
  if (proc.max_messages > 0 && proc.message_count >= proc.max_messages) {
    kill_process(proc, "message_limit_exceeded");
    return;
  }
  // max_message_bytes
  if (proc.max_message_bytes > 0 && proc.message_bytes >= proc.max_message_bytes) {
    kill_process(proc, "message_bytes_exceeded");
    return;
  }
}

// ---------------------------------------------------------------------------
// Process lifecycle
// ---------------------------------------------------------------------------

void scheduler::terminate_process(process &proc, value_t result) {
  procs_.set_status(proc, process_status::terminated);
  // Its locks go before on_complete runs (design 5.6); a hold left now is a leak, counted.
  if (const detail::lock_test_hooks *hooks = home_ ? home_->manager().test_hooks() : nullptr;
      hooks && hooks->before_terminate_end)
    hooks->before_terminate_end(proc);
  if (proc.locks && home_)
    home_->process_ended(proc, false);
  proc.exit_code = std::move(result);
  proc.state.stats.mark_complete();
  if (proc.on_complete) {
    proc.on_complete(proc.exit_code);
  }
  release_if_idle(proc);
}

void scheduler::kill_process(process &proc, const std::string &reason) {
  procs_.set_status(proc, process_status::killed);
  if (proc.locks && home_)
    home_->process_ended(proc, true); // a kill or a budget: the sections it was in are abandoned
  proc.exit_error = reason;
  proc.state.stats.mark_complete();
  release_if_idle(proc);
}

void scheduler::fail_process(process &proc, value_t exc, std::exception_ptr original) {
  procs_.set_status(proc, process_status::failed);
  if (proc.locks && home_)
    home_->process_ended(proc, true);
  proc.exit_error = exception_summary(exc);
  proc.exit_exception = std::move(exc);
  proc.exit_original = std::move(original);
  proc.state.stats.mark_complete();
  release_if_idle(proc);
}

void scheduler::release_if_idle(process &proc) {
  // What it leaked is garbage now (heap.h): noted in this scheduler's registry when it has one.
  note_process_exit(*evaluator_.context().registry);
  // A process stepping right now (one that killed itself) is released once its step is over.
  if (proc.pid != current_pid_)
    proc.release_state();
}

bool scheduler::pause(int pid) {
  verify_pump_owner(*this, "scheduler::pause");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (proc.status != process_status::ready && proc.status != process_status::running)
    return false;
  // If running, accumulate time up to now
  if (proc.status == process_status::running) {
    auto now = std::chrono::steady_clock::now();
    proc.accumulated_time += std::chrono::duration<double>(now - proc.last_run_start).count();
  }
  procs_.set_status(proc, process_status::paused);
  return true;
}

bool scheduler::resume(int pid) {
  verify_pump_owner(*this, "scheduler::resume");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (proc.status != process_status::paused)
    return false;
  procs_.set_status(proc, process_status::ready);
  return true;
}

bool scheduler::sleep(int pid, double seconds) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (proc.status != process_status::ready && proc.status != process_status::running)
    return false;
  const auto now = std::chrono::steady_clock::now();
  if (proc.status == process_status::running)
    proc.accumulated_time += std::chrono::duration<double>(now - proc.last_run_start).count();
  proc.wake_time = detail::time_after(now, seconds); // saturating: a huge sleep doesn't wrap
  procs_.set_status(proc, process_status::waiting);  // a timer for wake_time
  return true;
}

bool scheduler::yield_frame(int /*pid*/) {
  // No frame boundary in the synchronous scheduler — (await …) is identity here (the intrinsic
  // already returned its value; not parking lets the process simply continue).
  return false;
}

bool scheduler::receive_message(int pid, const std::string &path) {
  check_not_in_kernel("scheduler::receive_message");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (proc.status != process_status::ready && proc.status != process_status::running)
    return false;
  if (proc.status == process_status::running) {
    auto now = std::chrono::steady_clock::now();
    proc.accumulated_time += std::chrono::duration<double>(now - proc.last_run_start).count();
  }
  proc.recv_path = path;
  proc.recv_deadline.reset();
  procs_.set_status(proc, process_status::waiting); // indexed under its channel
  return true;
}

bool scheduler::receive_message_until(int pid, const std::string &path, double seconds) {
  if (!receive_message(pid, path))
    return false;
  process &proc = *procs_.find(pid);
  proc.recv_deadline = detail::time_after(std::chrono::steady_clock::now(), seconds);
  procs_.update(proc); // a timer for the deadline
  return true;
}

int scheduler::deliver_to_receivers(const std::string &path, const value_t &msg) {
  check_not_in_kernel("scheduler::deliver_to_receivers");
  return deliver_local(path, msg, /*tee=*/true);
}

int scheduler::deliver_local(const std::string &path, const value_t &msg, bool tee) {
  // IO-1: a host's post to a closed channel is dropped (a program's msg-send never gets here).
  if (!channels_.empty()) {
    detail::channel_table::entry *const e = channels_.find(path);
    if (e && e->closed) {
      ++e->dropped;
      return 0;
    }
    if (!e && channels_.reserved(path))
      return 0; // IO-9b: it has ended
  }
  // The processes waiting on `path`, from the receiver index (no scan).
  std::vector<process *> woken_list;
  woken_list.swap(woken_);
  procs_.take_receivers(path, woken_list);
  for (process *proc : woken_list) {
    proc->recv_path.reset();
    proc->recv_deadline.reset();
    proc->state.result = msg;
    // A call parked in the await_call phase takes the message; otherwise patch the nil
    // placeholder that msg-recv left in the parent frame.
    if (!deliver_await(proc->state, msg) && !proc->state.stack.empty() &&
        !proc->state.stack.back().results.empty())
      proc->state.stack.back().results.back() = msg;
    procs_.set_status(*proc, process_status::ready);
  }
  const int woken = static_cast<int>(woken_list.size());
  woken_list.clear();
  woken_.swap(woken_list);
  // If no process was waiting, queue for later msg-recv calls. A key with a policy has its own
  // cap (a program's send to it was refused or parked before this, so what is dropped here is a
  // host's or a `drop` policy's), and counts.
  detail::channel_table::entry *const flow = channels_.empty() ? nullptr : channels_.find(path);
  // The hosts waiting on it (IO-9b), each given this one.
  const std::size_t hosts = flow ? detail::channel_table::give(*flow, &msg, nullptr) : 0;
  if (woken == 0 && hosts == 0) {
    auto &q = pending_messages_[path];
    if (flow && flow->policy) {
      const std::size_t bytes = detail::message_bytes(msg);
      if (detail::channel_table::fits(*flow, q.size(), bytes)) {
        q.push(msg);
        flow->bytes += bytes;
        ++flow->sent;
        if (tee && !flow->policy->copies.empty())
          tee_out(*flow->policy, msg); // IO-1b: what it took, copied
      } else {
        ++flow->dropped;
      }
    } else if (max_pending_messages == 0 || q.size() < max_pending_messages) {
      q.push(msg);
      if (flow) {
        flow->bytes += detail::message_bytes(msg);
        ++flow->sent; // a key with state and no policy (a copy target) counts as async's does
      }
    } else if (flow) {
      ++flow->dropped;
    }
  } else if (flow) {
    ++flow->sent;
    if (tee && flow->policy && !flow->policy->copies.empty())
      tee_out(*flow->policy, msg); // IO-1b: what it took, copied
  }
  if (hosts > 0)
    channels_.drop_bare(path); // an undeclared key keeps no state for a host that has its message
  return woken + static_cast<int>(hosts);
}

std::optional<value_t> scheduler::pop_pending_message(const std::string &path) {
  auto it = pending_messages_.find(path);
  if (it == pending_messages_.end() || it->second.empty())
    return std::nullopt;
  auto msg = std::move(it->second.front());
  it->second.pop();
  if (it->second.empty())
    pending_messages_.erase(it);
  if (!channels_.empty())
    channel_popped(path, detail::message_bytes(msg)); // IO-1: room for a parked sender
  return msg;
}

std::size_t scheduler::pending_message_count(const std::string &path) const {
  auto it = pending_messages_.find(path);
  if (it == pending_messages_.end())
    return 0;
  return it->second.size();
}

std::size_t scheduler::total_pending_messages() const {
  std::size_t total = 0;
  for (const auto &[_, q] : pending_messages_)
    total += q.size();
  return total;
}

// ---------------------------------------------------------------------------
// Channel flow (IO-1: channel_flow.h; docs/roadmap/ARIADNE_STDIO.md 5.3). As async_scheduler's,
// with no other groups: every key is homed here.
// ---------------------------------------------------------------------------

bool scheduler::parked_sender(const process &p, const std::string &key) const {
  const std::string *on = channels_.parked_on(p.pid);
  return on && *on == key && p.status == process_status::waiting && p.recv_path &&
         *p.recv_path == detail::send_wait_key(key);
}

void scheduler::wake_with(process &p, const value_t &v) {
  p.recv_path.reset();
  p.recv_deadline.reset();
  p.state.result = v;
  if (!deliver_await(p.state, v) && !p.state.stack.empty() && !p.state.stack.back().results.empty())
    p.state.stack.back().results.back() = v;
  procs_.set_status(p, process_status::ready); // out of the receiver index
}

std::size_t scheduler::queued_bytes(const std::string &key) const {
  std::size_t bytes = 0;
  if (const auto q = pending_messages_.find(key); q != pending_messages_.end()) {
    std::queue<value_t> copy = q->second; // std::queue has no iteration; a declaration is rare
    for (; !copy.empty(); copy.pop())
      bytes += detail::message_bytes(copy.front());
  }
  return bytes;
}

void scheduler::prune_senders(detail::channel_table::entry &e, const std::string &key) {
  for (auto it = e.senders.begin(); it != e.senders.end();) {
    const process *p = it->host == 0 ? procs_.find(it->pid) : nullptr;
    if (it->host != 0 || (p && parked_sender(*p, key))) { // a host waits until it is told
      ++it;
      continue;
    }
    if (const std::string *on = channels_.parked_on(it->pid); on && *on == key)
      channels_.forget(it->pid);
    it = e.senders.erase(it);
  }
}

void scheduler::channel_popped(const std::string &key, std::size_t bytes) {
  detail::channel_table::entry *e = channels_.find(key);
  if (!e)
    return;
  e->bytes = e->bytes > bytes ? e->bytes - bytes : 0;
  if (e->closed && e->pacing.empty() && pending_message_count(key) == 0) {
    channels_.settle(key); // IO-9b
    return;                // no sender is parked on a closed key
  }
  // IO-1b: a key that copies, or that a key copies into, admits by park order across them.
  if (!e->pacing.empty() || (e->policy && !e->policy->copies.empty())) {
    admit_tee(key);
    return;
  }
  if (e->senders.empty())
    return;
  prune_senders(*e, key);
  while (!e->senders.empty()) {
    const auto q = pending_messages_.find(key);
    const std::size_t count = q == pending_messages_.end() ? 0 : q->second.size();
    if (!detail::channel_table::fits(*e, count, e->senders.front().bytes))
      return;
    detail::channel_table::parked next = std::move(e->senders.front());
    e->senders.pop_front();
    channels_.forget(next.pid);
    if (next.admit) // its state-bus send, now that it is admitted
      next.admit(next.msg, next.reply);
    pending_messages_[key].push(next.msg);
    e->bytes += next.bytes;
    ++e->sent;
    if (process *p = procs_.find(next.pid))
      wake_with(*p, std::holds_alternative<symbol>(next.reply.v) ? value_t() : next.reply);
    if (next.done)
      next.done(true); // a host's (IO-9b)
  }
}

bool scheduler::declare_channel(const std::string &key, const channel_flow_policy &policy) {
  if (!policy.copies.empty() && !detail::copies_refusal(key, policy.copies).empty())
    return false; // IO-1b: more than 8 copies, itself, a '#' key, or one twice
  detail::channel_table::entry *e = channels_.find(key);
  if (e && e->policy)
    return *e->policy == policy;
  if (!e)
    e = &flow_entry(key);
  e->policy = policy; // new, or closed (or copied into) before it was declared
  // IO-1b: each copy paces this key's senders: a pop or a close there admits them.
  for (const std::string &c : policy.copies) {
    channels_.note_copier(c, key);
    std::vector<std::string> &pacing = flow_entry(c).pacing;
    if (std::find(pacing.begin(), pacing.end(), key) == pacing.end())
      pacing.push_back(key);
  }
  return true;
}

send_gate scheduler::check_send(const std::string &key, std::size_t bytes) {
  if (channels_.empty())
    return send_gate::open;
  detail::channel_table::entry *e = channels_.find(key);
  if (!e)
    return channels_.reserved(key) ? send_gate::closed : send_gate::open;
  if (e->closed)
    return send_gate::closed;
  if (!e->policy)
    return send_gate::open;
  if (!e->policy->copies.empty())
    return check_tee_send(*e, key, bytes); // IO-1b
  return check_policy_send(*e, key, bytes);
}

send_gate scheduler::check_policy_send(detail::channel_table::entry &e, const std::string &key,
                                       std::size_t bytes) {
  if (taker_waits(key))
    return send_gate::open; // a receiver takes it
  if (!e.senders.empty())
    prune_senders(e, key);
  if (e.policy->full == channel_full::wait && !e.senders.empty())
    return send_gate::park; // behind the senders parked before it
  const auto q = pending_messages_.find(key);
  const std::size_t count = q == pending_messages_.end() ? 0 : q->second.size();
  if (detail::channel_table::fits(e, count, bytes))
    return send_gate::open;
  switch (e.policy->full) {
  case channel_full::drop:
    return send_gate::open; // deliver_to_receivers drops it, and counts it
  case channel_full::refuse:
    ++e.refused;
    return send_gate::full;
  case channel_full::wait:
    return send_gate::park;
  }
  return send_gate::open;
}

bool scheduler::park_sender(int pid, const std::string &key, value_t msg, value_t reply,
                            std::optional<double> seconds, send_admit_fn admit) {
  const std::string wait = detail::send_wait_key(key);
  const bool parked =
      seconds ? receive_message_until(pid, wait, *seconds) : receive_message(pid, wait);
  if (!parked)
    return false;
  const std::size_t bytes = detail::message_bytes(msg);
  channels_.park(key, {pid, std::move(msg), std::move(reply), bytes, std::move(admit)});
  ++channels_.get(key).waited;
  return true;
}

int scheduler::close_channel(const std::string &key, const std::string &code,
                             const std::string &reason) {
  detail::channel_table::entry *found = channels_.find(key);
  if (found ? found->closed : channels_.reserved(key))
    return 0;
  if (!found)
    found = &flow_entry(key);
  found->closed = true;
  found->end = {code, reason};
  // Every receiver parked on it: nil after done, else a raise at its receive.
  std::vector<process *> list;
  procs_.take_receivers(key, list);
  for (process *p : list)
    answer_closed(*p, found->end);
  detail::channel_table::give(*found, nullptr, &found->end); // the hosts waiting on it
  // Every sender parked on it: its msg-send returns closed, and its message is dropped.
  std::deque<detail::channel_table::parked> senders;
  senders.swap(found->senders);
  wake_senders_closed(senders, key, found->end);
  // IO-1b: a closed copy paces no more (a copy into it is dropped), so the senders it held go on.
  if (!found->pacing.empty())
    admit_tee(key);
  if (pending_message_count(key) == 0)
    channels_.settle(key); // IO-9b: a reserved key keeps nothing once it is drained
  return 1;
}

std::size_t scheduler::release_channels(const std::string &prefix) {
  if (channels_.empty())
    return 0;
  auto taken = channels_.take_under(prefix);
  for (auto &[key, e] : taken) {
    const channel_end released = detail::released_end();
    detail::channel_table::give(e, nullptr, &released);
    wake_senders_closed(e.senders, key, released);
  }
  if (!taken.empty())
    admit_all_tees(); // IO-1b: a released copy paces no more
  return taken.size();
}

bool scheduler::release_channel(const std::string &key) {
  if (taker_waits(key) || procs_.receivers_on(detail::send_wait_key(key)) > 0)
    return false; // a process, or a host, waits on it, to receive or to send
  bool paced = false;
  if (!channels_.empty())
    if (detail::channel_table::entry *e = channels_.find(key)) {
      prune_senders(*e, key);
      if (!e->senders.empty())
        return false;
      paced = !e->pacing.empty();
      channels_.erase(key);
    }
  pending_messages_.erase(key);
  if (paced)
    admit_all_tees(); // IO-1b: a released copy paces no more
  return true;
}

int scheduler::deliver_past_capacity(const std::string &key, const value_t &msg) {
  check_not_in_kernel("scheduler::deliver_past_capacity");
  return deliver_uncapped(key, msg, /*tee=*/true);
}

int scheduler::deliver_uncapped(const std::string &key, const value_t &msg, bool tee) {
  detail::channel_table::entry *const flow = channels_.empty() ? nullptr : channels_.find(key);
  if (!flow || !flow->policy || flow->closed || taker_waits(key))
    return deliver_local(key, msg, tee);
  // No receiver waits (deliver_local would queue it, or drop it for want of room): queue
  // it whatever the room, counted as sent (IO-Q3 (a)).
  const std::size_t bytes = detail::message_bytes(msg);
  pending_messages_[key].push(msg);
  flow->bytes += bytes;
  ++flow->sent;
  if (tee && !flow->policy->copies.empty())
    tee_out(*flow->policy, msg); // IO-1b: what it took, copied
  return 0;
}

void scheduler::answer_closed(process &p, const channel_end &end) {
  if (end.code == "done") {
    wake_with(p, value_t());
    return;
  }
  p.recv_path.reset();
  p.recv_deadline.reset();
  // Its own error: a raise writes its traceback and cause into the one it throws.
  raise_at_park(p.state, channel_closed_error("msg-recv", end));
  procs_.set_status(p, process_status::ready);
}

// Tee (IO-1b), as async_scheduler's, with no other groups.

detail::channel_table::entry &scheduler::flow_entry(const std::string &key) {
  if (detail::channel_table::entry *e = channels_.find(key))
    return *e;
  const std::size_t bytes = queued_bytes(key);
  detail::channel_table::entry &e = channels_.get(key);
  e.bytes = bytes;
  // The keys declared to copy into it already (its state was released, and is made again).
  if (const std::vector<std::string> *by = channels_.copiers_of(key))
    e.pacing = *by;
  return e;
}

bool scheduler::taker_waits(const std::string &key) const {
  if (procs_.receivers_on(key) > 0)
    return true;
  const detail::channel_table::entry *e = channels_.empty() ? nullptr : channels_.find(key);
  return e && !e->takers.empty(); // a host's (IO-9b)
}

bool scheduler::copy_room(const std::string &key, std::size_t bytes) const {
  const detail::channel_table::entry *e = channels_.find(key);
  if (!e || e->closed || !e->policy || e->policy->full != channel_full::wait)
    return true; // undeclared, closed, drop or refuse: a full one drops the copy, and counts it
  if (taker_waits(key))
    return true;
  return detail::channel_table::fits(*e, pending_message_count(key), bytes);
}

void scheduler::tee_out(const channel_flow_policy &policy, const value_t &msg) {
  // One hop: each copy is delivered without its own target's copies, in an envelope of its own.
  for (const std::string &c : policy.copies)
    deliver_local(c, detail::copy_envelope(msg), /*tee=*/false);
}

send_gate scheduler::check_tee_send(detail::channel_table::entry &e, const std::string &key,
                                    std::size_t bytes) {
  if (!e.senders.empty())
    prune_senders(e, key);
  if (!taker_waits(key) && !detail::channel_table::fits(e, pending_message_count(key), bytes)) {
    switch (e.policy->full) {
    case channel_full::drop:
      return send_gate::open; // deliver_to_receivers drops it, and counts it
    case channel_full::refuse:
      ++e.refused;
      return send_gate::full;
    case channel_full::wait:
      return send_gate::park;
    }
  }
  if (!e.senders.empty())
    return send_gate::park;
  for (const std::string &c : e.policy->copies)
    if (!copy_room(c, bytes))
      return send_gate::park;
  return send_gate::open;
}

bool scheduler::admit_head(const std::string &key) {
  detail::channel_table::entry *e = channels_.find(key);
  if (!e || e->closed)
    return false;
  while (!e->senders.empty()) {
    if (e->senders.front().host != 0)
      break; // a host's waits until it is told
    const int pid = e->senders.front().pid;
    if (const process *p = procs_.find(pid); p && parked_sender(*p, key))
      break;
    if (const std::string *on = channels_.parked_on(pid); on && *on == key)
      channels_.forget(pid);
    e->senders.pop_front();
  }
  if (e->senders.empty())
    return false;
  const std::size_t bytes = e->senders.front().bytes;
  if (e->policy && !e->senders.front().copy)
    for (const std::string &c : e->policy->copies)
      if (!copy_room(c, bytes))
        return false;
  const bool room =
      taker_waits(key) || detail::channel_table::fits(*e, pending_message_count(key), bytes);
  if (!room && (!e->policy || e->policy->full == channel_full::wait))
    return false;
  detail::channel_table::parked next = std::move(e->senders.front());
  e->senders.pop_front();
  channels_.forget(next.pid);
  process *const p = procs_.find(next.pid);
  if (room) {
    if (next.admit) // its state-bus send, now that it is admitted
      next.admit(next.msg, next.reply);
    deliver_local(key, next.msg, /*tee=*/!next.copy);
    if (p) // a symbol reply (print's, IO-2) gives nil
      wake_with(*p, std::holds_alternative<symbol>(next.reply.v) ? value_t() : next.reply);
    if (next.done)
      next.done(true);
    return true;
  }
  if (e->policy->full == channel_full::drop) {
    if (next.admit)
      next.admit(next.msg, next.reply);
    ++e->dropped;
    if (p) // a print's line dropped by a full `drop` stdout gives nil, as one made now would
      wake_with(*p, std::holds_alternative<symbol>(next.reply.v) ? value_t() : next.reply);
  } else {
    ++e->refused;
    if (const auto *verb = p ? std::get_if<symbol>(&next.reply.v) : nullptr) {
      // IO-2: a print refused by a full `refuse` stdout raises, as one made now would.
      p->recv_path.reset();
      p->recv_deadline.reset();
      raise_at_park(p->state, stdio_refused_error(verb->name.c_str(), key));
      procs_.set_status(*p, process_status::ready);
    } else if (p)
      wake_with(*p, make_dict({{"status", value_t(std::string("error"))},
                               {"path", field(next.reply, "path") ? *field(next.reply, "path")
                                                                  : value_t(std::string())},
                               {"reason", value_t(std::string("full"))}}));
  }
  if (next.done)
    next.done(true); // over, by the channel's own policy
  return true;
}

void scheduler::admit_tee(const std::string &key) {
  const detail::channel_table::entry *e = channels_.find(key);
  if (!e)
    return;
  std::vector<std::string> keys;
  keys.reserve(1 + e->pacing.size());
  keys.push_back(key);
  keys.insert(keys.end(), e->pacing.begin(), e->pacing.end());
  std::vector<std::pair<std::uint64_t, std::size_t>> heads;
  for (;;) {
    heads.clear();
    for (std::size_t i = 0; i < keys.size(); ++i)
      if (const detail::channel_table::entry *x = channels_.find(keys[i]); x && !x->senders.empty())
        heads.emplace_back(x->senders.front().seq, i);
    std::sort(heads.begin(), heads.end());
    const auto settled = std::find_if(heads.begin(), heads.end(),
                                      [&](const auto &h) { return admit_head(keys[h.second]); });
    if (settled == heads.end())
      return;
  }
}

void scheduler::admit_all_tees() {
  std::vector<std::string> keys;
  for (const auto &[k, e] : channels_.all())
    if (!e.senders.empty() && e.policy && !e.policy->copies.empty())
      keys.push_back(k);
  for (const std::string &k : keys)
    while (admit_head(k)) {
    }
}

void scheduler::wake_senders_closed(std::deque<detail::channel_table::parked> &senders,
                                    const std::string &key, const channel_end &end) {
  for (detail::channel_table::parked &s : senders) {
    if (s.host != 0) {
      if (s.done)
        s.done(false);
      continue;
    }
    process *p = procs_.find(s.pid);
    if (!p || !parked_sender(*p, key)) {
      if (const std::string *on = channels_.parked_on(s.pid); on && *on == key)
        channels_.forget(s.pid);
      continue;
    }
    channels_.forget(s.pid);
    if (const auto *verb = std::get_if<symbol>(&s.reply.v)) {
      // IO-2: a parked print raises as a later one would (IO-Q2 (a)).
      p->recv_path.reset();
      p->recv_deadline.reset();
      raise_at_park(p->state, channel_closed_error(verb->name.c_str(), end));
      procs_.set_status(*p, process_status::ready);
      continue;
    }
    value_t closed = make_dict(
        {{"status", value_t(std::string("error"))},
         {"path", field(s.reply, "path") ? *field(s.reply, "path") : value_t(std::string())},
         {"reason", value_t(std::string("closed"))}});
    wake_with(*p, closed);
  }
  senders.clear();
}

// A host's ends (IO-9b; ARIADNE_STDIO.md 5.10).

host_send_result scheduler::host_send(const std::string &key, value_t msg, host_sent_fn done) {
  return send_for_host(key, std::move(msg), std::move(done), /*copy=*/false);
}

host_send_result scheduler::host_send_copy(const std::string &key, value_t msg, host_sent_fn done) {
  return send_for_host(key, std::move(msg), std::move(done), /*copy=*/true);
}

host_send_result scheduler::send_for_host(const std::string &key, value_t msg, host_sent_fn done,
                                          bool copy) {
  check_not_in_kernel("scheduler::host_send");
  verify_pump_owner(*this, "scheduler::host_send");
  using kind = host_send_result::kind;
  const std::size_t bytes = detail::message_bytes(msg);
  detail::channel_table::entry *const own =
      copy && !channels_.empty() ? channels_.find(key) : nullptr;
  switch (own && !own->closed && own->policy ? check_policy_send(*own, key, bytes)
                                             : check_send(key, bytes)) {
  case send_gate::closed:
    return {kind::closed, 0};
  case send_gate::full:
    return {kind::full, 0};
  case send_gate::park: {
    const std::uint64_t ticket =
        channels_.park_host(key, std::move(msg), bytes, std::move(done), copy);
    ++channels_.get(key).waited;
    return {kind::parked, ticket};
  }
  case send_gate::open:
    break;
  }
  deliver_local(key, msg, /*tee=*/!copy);
  return {kind::taken, 0};
}

bool scheduler::cancel_host_send(const std::string &key, std::uint64_t ticket) {
  verify_pump_owner(*this, "scheduler::cancel_host_send");
  if (!channels_.cancel_host(key, ticket))
    return false;
  // A sender behind it may fit where it did not.
  channel_popped(key, 0);
  return true;
}

bool scheduler::admit_host_send(const std::string &key, std::uint64_t ticket) {
  verify_pump_owner(*this, "scheduler::admit_host_send");
  const std::optional<detail::channel_table::parked> next = channels_.take_host(key, ticket);
  if (!next)
    return false;
  deliver_uncapped(key, next->msg, /*tee=*/!next->copy);
  if (next->done)
    next->done(true);
  return true;
}

host_receive_result scheduler::host_receive(const std::string &key, host_take_fn take) {
  check_not_in_kernel("scheduler::host_receive");
  verify_pump_owner(*this, "scheduler::host_receive");
  using kind = host_receive_result::kind;
  host_receive_result r;
  if (std::optional<value_t> msg = pop_pending_message(key)) {
    r.what = kind::message;
    r.msg = std::move(*msg);
  } else if (const channel_end *end = channel_closed(key)) {
    r.what = kind::closed;
    r.end = *end;
  } else {
    r.what = kind::waiting;
    r.ticket = channels_.wait_host(flow_entry(key), std::move(take));
  }
  return r;
}

bool scheduler::cancel_host_receive(const std::string &key, std::uint64_t ticket) {
  verify_pump_owner(*this, "scheduler::cancel_host_receive");
  return channels_.cancel_taker(key, ticket);
}

bool scheduler::post_call(std::function<void(scheduler_base &)> fn) {
  control_cmd cmd;
  cmd.what = control_cmd::kind::query;
  cmd.query = [this, fn = std::move(fn)](scheduler_base &s) {
    fn(s);
    if (on_call_)
      on_call_();
  };
  return post_control(-1, std::move(cmd)); // a query names no process
}

const channel_end *scheduler::channel_closed(const std::string &key) const {
  return channels_.empty() ? nullptr : channels_.end_of(key);
}

bool scheduler::channel_declared(const std::string &key) const {
  if (channels_.empty())
    return false;
  const detail::channel_table::entry *e = channels_.find(key);
  return e && e->policy.has_value();
}

channel_stats scheduler::get_channel_stats(const std::string &key) const {
  channel_stats s;
  s.policy.capacity = max_pending_messages;
  s.queued = pending_message_count(key);
  s.receivers = procs_.receivers_on(key);
  const detail::channel_table::entry *e = channels_.empty() ? nullptr : channels_.find(key);
  if (!e) {
    s.bytes = queued_bytes(key);
    if (const channel_end *const end = channel_closed(key)) { // IO-9b: a reserved key that ended
      s.closed = true;
      s.end = *end;
    }
    return s;
  }
  s.state = true;
  s.declared = e->policy.has_value();
  if (e->policy)
    s.policy = *e->policy;
  s.bytes = e->bytes;
  s.receivers += e->takers.size();
  for (const detail::channel_table::parked &p : e->senders) {
    const process *const proc = p.host == 0 ? procs_.find(p.pid) : nullptr;
    if (p.host != 0 || (proc && parked_sender(*proc, key)))
      ++s.senders;
  }
  s.sent = e->sent;
  s.dropped = e->dropped;
  s.refused = e->refused;
  s.waited = e->waited;
  s.closed = e->closed;
  s.end = e->end;
  return s;
}

namespace {
// The snapshot verb's rule for a stdio binding (IO-2d): every slot a channel key its host made
// for its own edge, or the stdin it left at its end (stdio_pump::binding). A snapshot carries no
// binding, and the verb's restore gives the process its restorer's, so a process bound to its
// host's edge alone loses nothing; a slot rebound to another channel, the host's other output
// among them, or to null, would be lost, and so would one left on today's path. Hosts' own
// snapshots and the coordinator's migrate have no restorer to give one, and keep refusing any
// binding.
bool only_host_edge(const stdio_binding &b) {
  for (const stdio_name n : {stdio_name::in, stdio_name::out, stdio_name::err})
    if (!b[n].as_hosts())
      return false;
  return true;
}

// Whether `key` is one of the edge keys `b` binds (its host's own).
bool host_edge_key(const stdio_binding *b, const std::string &key) {
  if (!b)
    return false;
  for (const stdio_name n : {stdio_name::in, stdio_name::out, stdio_name::err})
    if ((*b)[n].k == stdio_slot::kind::channel && (*b)[n].host_owned && (*b)[n].key == key)
      return true;
  return false;
}
} // namespace

bool scheduler::reserve_channels(const std::string &prefix) {
  verify_pump_owner(*this, "scheduler::reserve_channels");
  channels_.reserve(prefix);
  return true;
}

bool scheduler::channel_reserved(const std::string &key) const {
  return !channels_.empty() && channels_.reserved(key);
}

bool scheduler::channel_host_sends(const std::string &key) const {
  return !channels_.empty() && channels_.host_sends(key);
}

bool scheduler::hold_handle(host_handle h) {
  verify_pump_owner(*this, "scheduler::hold_handle");
  return handles_.hold(std::move(h));
}

bool scheduler::drop_handle(const std::string &name) {
  verify_pump_owner(*this, "scheduler::drop_handle");
  return handles_.drop(name);
}

std::string scheduler::channel_move_refusal(int pid, bool by_verb) const {
  const process *p = procs_.find(pid);
  if (!p)
    return {};
  // IO-2's own Q6 (b): a binding names keys of this host's edge, which a move can't carry yet.
  // The verb takes one that names nothing else (only_host_edge), since its restore gives the
  // process a binding again, but not a read of the edge's stdin under way: that key may have no
  // state yet, and a move can't carry the wait.
  if (p->stdio && p->stdio->any_bound()) {
    if (!by_verb || !only_host_edge(*p->stdio))
      return "pid " + std::to_string(pid) +
             " has a stdio binding (its stdin, stdout or stderr is bound; a move can't carry it "
             "yet)";
    if (p->status == process_status::waiting && p->recv_path &&
        host_edge_key(p->stdio.get(), *p->recv_path))
      return "pid " + std::to_string(pid) + " waits on its host's " + *p->recv_path +
             " (a move can't carry a wait on the edge yet)";
  }
  // IO-9b: a program it started, or one with a channel under its chroot, stays with this host.
  if (!handles_.empty()) {
    const host_handle *h = handles_.started_by(pid);
    if (h || (h = handles_.under(p->root_path)))
      return "pid " + std::to_string(pid) + " has a live program (" + h->name +
             "), which stays with its host";
  }
  if (channels_.empty())
    return {};
  if (const std::string *on = channels_.parked_on(pid); on && parked_sender(*p, *on))
    return "pid " + std::to_string(pid) + " is a sender parked on the full channel " + *on +
           " (a move can't carry channel flow yet)";
  if (p->status == process_status::waiting && p->recv_path && channels_.find(*p->recv_path))
    return "pid " + std::to_string(pid) + " waits on the channel " + *p->recv_path +
           ", which has a policy or an end (a move can't carry them yet)";
  // An unchrooted process has every key under its root, the edge's too; for the verb those are
  // its host's, which a move leaves where they are.
  if (channels_.any_under(p->root_path))
    for (const auto &[key, e] : channels_.all())
      if ((p->root_path.empty() || key == p->root_path ||
           (key.size() > p->root_path.size() &&
            key.compare(0, p->root_path.size(), p->root_path) == 0 &&
            key[p->root_path.size()] == '.')) &&
          !(by_verb && host_edge_key(p->stdio.get(), key)))
        return "pid " + std::to_string(pid) + "'s channel " + key +
               " has a policy or an end (a move can't carry them yet)";
  return {};
}

bool scheduler::kill(int pid) { return kill(pid, "killed_by_user"); }

bool scheduler::kill(int pid, const std::string &reason) {
  check_not_in_kernel("scheduler::kill");
  verify_pump_owner(*this, "scheduler::kill");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (is_finished(proc.status))
    return false;
  kill_process(proc, reason);
  return true;
}

int scheduler::restore(process_ptr proc) {
  verify_pump_owner(*this, "scheduler::restore");
  return restore_in(std::move(proc), nullptr);
}

int scheduler::restore_in(process_ptr proc, intrinsics_context *ctx, int at) {
  // A stack that holds a lock (a lock_body with its hold, or a lock_enter woken with a grant)
  // can't be restored: no snapshot makes one, and its hold is no restored process's (protocol
  // 5.11; LW-12).
  // The program a running handler interrupted (saved_stack, MC.3) is checked too.
  for (const std::vector<eval_frame> *stack : {&proc->state.stack, &proc->saved_stack})
    for (const eval_frame &f : *stack) {
      const bool body = f.phase == eval_phase::lock_body;
      const bool enter = f.phase == eval_phase::lock_enter;
      if (!(body || enter) || f.extra_vals.size() < 7)
        continue;
      const std::size_t slot = body ? 6 : 3; // lock_frame_slot::hold / wait_or_outcome
      if (std::holds_alternative<int64_t>(f.extra_vals[slot].v))
        throw std::invalid_argument("restore: the process's stack holds a lock");
    }
  const int pid = at >= 0 ? at : next_pid_++;
  proc->pid = pid;
  // Parked again in the wait it was snapshotted in (MC.3), else ready. This scheduler has no frame
  // boundaries, so a wait for the next frame is over at once, as (await v) is here.
  const bool parked = !is_finished(proc->status) && detail::keep_park(*proc, false);
  if (!is_finished(proc->status))
    proc->status = parked ? process_status::waiting : process_status::ready;
  // A restored process is a new one: no lock of the one it was made from comes with it.
  proc->locks.reset();
  proc->lock_waiting = false;
  proc->lock_deadline.reset();
  proc->lock_expired_pending = false;
  proc->inherited_priority = INT_MAX;
  proc->create_time = std::chrono::steady_clock::now();
  // Its watches (MC.4), before it goes in the table (the tree's lookups may throw), each pinned at
  // its root as state-watch pins it: the root of `ctx`, the context its host built (MC.7), whose
  // registry records them too; else a chrooted process's is the node at its root_path under the
  // tree, made if missing (one create-or-get), an unchrooted one's the watch root (null: resolved
  // there). A change made since the snapshot is queued, as a poll would see it.
  if (!proc->watch_handlers.empty() && !is_finished(proc->status)) {
    boost::shared_ptr<cvc::state> pin;
    const boost::shared_ptr<cvc::state> under = host_held(watch_root_);
    if (ctx && !ctx->root_pins.empty()) {
      pin = ctx->root_pins.back();
    } else if (!proc->root_path.empty()) {
      // With no tree to find a chrooted process's root in, its watches would resolve under
      // whatever root is set later, outside its chroot: refused, before anything here changes.
      if (!under)
        throw std::invalid_argument("restore: process " + std::to_string(pid) +
                                    " watches under its root " + proc->root_path +
                                    ", and this scheduler has no watch root (set_watch_root)");
      pin = under->sharedChild(under, proc->root_path);
    }
    for (auto &[id, entry] : proc->watch_handlers) {
      entry.root = pin;
      const boost::shared_ptr<cvc::state> &start = pin ? pin : under;
      if (!start)
        continue;
      if (const boost::shared_ptr<cvc::state> node = start->findDescendantShared(start, entry.path))
        if (std::string now = node->value(); now != entry.last_value) {
          entry.last_value = std::move(now);
          proc->pending_watch_events.push_back({id});
        }
    }
    if (ctx)
      for (const auto &[id, entry] : proc->watch_handlers)
        ctx->watches[id] = {entry.path, entry.handler, [] {}};
  }
  process &added = *procs_.insert(std::move(proc));
  if (!added.watch_handlers.empty())
    watch_roots_.invalidate();
  // A message already waiting on its key is the one its receive would have taken; it leaves the
  // queue once the frame took it. A key closed and drained since (IO-1) answers it as its close
  // answered the receivers parked then.
  if (parked && added.recv_path) {
    const auto queue = pending_messages_.find(*added.recv_path);
    if (queue == pending_messages_.end() || queue->second.empty()) {
      if (const channel_end *end = channel_closed(*added.recv_path))
        answer_closed(added, *end);
    } else {
      const value_t msg = queue->second.front();
      added.state.result = msg;
      if (!deliver_await(added.state, msg) && !added.state.stack.empty() &&
          !added.state.stack.back().results.empty())
        added.state.stack.back().results.back() = msg;
      added.recv_path.reset();
      added.recv_deadline.reset();
      procs_.set_status(added, process_status::ready);
      const std::string key = queue->first;
      queue->second.pop();
      if (queue->second.empty())
        pending_messages_.erase(queue);
      if (!channels_.empty())
        channel_popped(key, detail::message_bytes(msg)); // IO-1
    }
  }
  return pid;
}

bool scheduler::snapshot(int pid, cvc::state &node, bool by_verb) const {
  const auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  if (!channel_move_refusal(pid, by_verb).empty())
    return false; // IO-1: the codec carries no channel flow yet
  encode_process(node, *it->second);
  return true;
}

std::string scheduler::snapshot_refusal(int pid, std::string *what, bool by_verb) const {
  const auto refuse = [&](const char *name, const std::string &why) {
    if (what)
      *what = name;
    return "snapshot: pid " + std::to_string(pid) + " " + why;
  };
  const process *const p = procs_.find(pid);
  if (!p)
    return refuse("unknown", "is not here");
  if (pid == current_pid_)
    return refuse("current", "is being stepped (a snapshot is taken between steps)");
  if (p->state.data_work) // a script being read is written
    return refuse("data work", "has deep-data work in flight");
  if (p->lock_waiting || (p->locks && p->locks->ticket) || p->lock_expired_pending)
    return refuse("lock wait", "waits for a lock");
  if (detail::lock_home::holds_locks(*p))
    return refuse("holder", "holds locks: " + detail::lock_home::describe_holds(*p));
  if (std::string why = channel_move_refusal(pid, by_verb); !why.empty()) { // "pid 12 is a ..."
    if (what)
      *what = "channel flow";
    return "snapshot: " + why;
  }
  // The isolation walk, in reach mode, as async_scheduler::can_snapshot's for a family of one:
  // every other process here is an outsider, and so is every message waiting on a channel.
  std::vector<value_t> waiting;
  for (const auto &[key, queue] : pending_messages_)
    for (std::queue<value_t> q = queue; !q.empty(); q.pop())
      waiting.push_back(q.front());
  std::vector<const process *> outsiders;
  outsiders.reserve(procs_.size());
  for (const auto &[other, pp] : procs_.all())
    if (other != pid)
      outsiders.push_back(pp.get());
  const process *const members[] = {p};
  isolation_options walk;
  walk.how = isolation_options::mode::reach;
  walk.outsiders = outsiders;
  walk.outsider_values = waiting;
  const isolation_report r = check_isolated(members, walk);
  if (r)
    return std::string();
  std::string m = r.message(); // "move: pid 12 shares a list with pid 7 (global_env.acc[3])"
  if (m.rfind("move: ", 0) == 0)
    m.replace(0, 4, "snapshot");
  if (r.what == isolation_report::verdict::shared && r.outsider < 0)
    m += ", which a message waiting on a channel holds";
  if (what)
    *what = "shared";
  return m;
}

int scheduler::restore(cvc::state &node, environment_ptr natives) {
  return restore_with(
      node, [&natives](const process &) { return restore_env{natives, nullptr, nullptr}; });
}

int scheduler::restore_with(cvc::state &node, const restore_env_fn &env_for) {
  verify_pump_owner(*this, "scheduler::restore");
  // The decode tracks class scopes in its evaluation context's registry.
  std::vector<decoded_scope> scopes;
  process_ptr proc = decode_process(node, &evaluator_.context(), &scopes);
  proc->pid = next_pid_++; // drawn before env_for, which sees the process as it will be
  restore_env env = env_for ? env_for(*proc) : restore_env{};
  rebind_natives(std::span<const process_ptr>(&proc, 1),
                 std::span<const environment_ptr>(&env.env, 1), scopes);
  if (env.keep_alive)
    proc->keep_alive = std::move(env.keep_alive);
  if (env.admit) // the restore verb: what its restorer gives the process, or a refusal
    env.admit(*proc);
  const int pid = proc->pid;
  return restore_in(std::move(proc), env.context, pid);
}

int scheduler::fork(int pid) {
  verify_pump_owner(*this, "scheduler::fork");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return -1;
  auto &parent = *it->second;
  if (parent.status != process_status::ready && parent.status != process_status::running)
    return -1;
  // Deep-data work in flight (a function collections.map calls, say) is not copied: a child
  // could not finish the call its stack waits on. A heap measurement waits on no frame, so a
  // child without it is whole, unless the measurement runs on top of such work.
  if (waits_on_data_work(parent.state))
    return -1;
  // Nor the work a job does in its own step (a native's job forking the process stepping, or a
  // generator's body): the job lives on the native stack, not in the state, and the call at the
  // top of the stack waits on it.
  if (pid == current_pid() && evaluator_.context().data_jobs > 0)
    return -1;
  // A holder can't fork: the child would run inside sections it doesn't hold (design 5.11).
  if (parent.locks && !parent.locks->holds.empty())
    return -1;

  int child_pid = next_pid_++;
  auto child = make_process();
  child->pid = child_pid;
  child->name = parent.name + "-fork";
  child->status = process_status::ready;
  child->priority = parent.priority;
  child->uid = parent.uid;
  child->gid = parent.gid;
  child->root_path = parent.root_path;
  child->owner = parent.owner; // td B28: a host reaps the child with its parent (kill_owner)
  child->owner_root = parent.owner_root;
  child->stdio = parent.stdio; // IO-2: a fork keeps its parent's stdin, stdout and stderr
  child->priority_floor = parent.priority_floor; // design 7.2: fork copies the floor
  child->priority_floor_explicit = parent.priority_floor_explicit;
  child->max_steps = parent.max_steps;
  child->max_time = parent.max_time;
  child->max_memory = parent.max_memory;
  child->max_alloc_bytes = parent.max_alloc_bytes;
  child->heap_check_steps = parent.heap_check_steps;
  child->max_messages = parent.max_messages;
  child->max_message_bytes = parent.max_message_bytes;
  child->async_steps_per_cpu_ms = parent.async_steps_per_cpu_ms; // what its async calls cost
  child->signal_handlers = parent.signal_handlers;
  child->create_time = std::chrono::steady_clock::now();
  child->parent_pid = pid;
  child->keep_alive = parent.keep_alive; // it shares the parent's context (td 4.15)

  // Deep copy evaluator state
  child->state.root_expr = parent.state.root_expr;
  child->state.result = parent.state.result;
  child->state.done = parent.state.done;
  child->state.stack = parent.state.stack; // Copy stack
  child->state.user_macros = parent.state.user_macros;
  child->state.data_step_nodes = parent.state.data_step_nodes;
  // Create fresh env as a copy of parent's bindings
  auto child_env = std::make_shared<environment>();
  if (parent.state.global_env) {
    child_env->bindings = parent.state.global_env->bindings;
    child_env->outer = parent.state.global_env->outer;
  }
  child->state.global_env = child_env;
  detail::fork_scopes(child->state, parent.state.global_env, child_env);
  // Forked from inside its own step (the DSL's (fork), td B28): the top frame is the call that
  // applies fork, which the parent finishes with the child's pid. The child's copy is finished
  // here with 0, as hand_up finishes a call, so the child goes on after the call instead of
  // calling fork again.
  if (pid == current_pid() && !child->state.stack.empty()) {
    std::vector<eval_frame> &stack = child->state.stack;
    stack.pop_back();
    if (!stack.empty()) {
      stack.back().results.push_back(value_t(static_cast<int64_t>(0)));
    } else {
      child->state.result = value_t(static_cast<int64_t>(0));
      child->state.done = true;
    }
  }
  child->state.stats.start();

  // Child result = 0, parent result = child_pid
  // (set on caller's evaluator result so next step picks it up)
  parent.state.result = value_t(static_cast<int64_t>(child_pid));
  child->state.result = value_t(static_cast<int64_t>(0));

  procs_.insert(std::move(child));
  return child_pid;
}

// ---------------------------------------------------------------------------
// Process control setters
// ---------------------------------------------------------------------------

bool scheduler::set_priority(int pid, int priority) {
  verify_pump_owner(*this, "scheduler::set_priority");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->priority = priority;
  procs_.update(*it->second); // its run-queue level, under the priority policies
  if (it->second->locks && home_)
    home_->set_base(*it->second); // the manager's mirror of the base (protocol 5.8, I8)
  return true;
}

// ---------------------------------------------------------------------------
// Priorities (docs/STATE_EXEC_LOCKS.md 7.4)
// ---------------------------------------------------------------------------

namespace {
// The effective priority get-priority and inspect report: the one the pick uses, which under
// round_robin is the base (design 7.1).
int reported_effective(const process &p, scheduling_policy policy) {
  return policy == scheduling_policy::round_robin ? p.priority : p.effective_priority();
}

// The descent walk's lookup (design 7.2): a live process of `procs`.
std::function<const process *(int)> live_in(const detail::process_table &procs) {
  return [&procs](int pid) -> const process * {
    const process *p = procs.find(pid);
    return p && !is_finished(p->status) ? p : nullptr;
  };
}
} // namespace

std::optional<priority_info> scheduler::get_priority(int pid) const {
  const process *p = procs_.find(pid);
  if (!p)
    return std::nullopt;
  return priority_info{p->priority, reported_effective(*p, policy_), detail::floor_of(*p), policy_,
                       p->priority_floor_explicit};
}

priority_change scheduler::set_priority_checked(int caller_pid, int pid, int priority) {
  verify_pump_owner(*this, "scheduler::set_priority_checked");
  const process *caller = procs_.find(caller_pid);
  const process *target = procs_.find(pid);
  if (!caller || !target)
    return priority_change::unknown;
  const priority_change r =
      detail::check_priority_change(*caller, *target, priority, live_in(procs_));
  if (r == priority_change::applied)
    set_priority(pid, priority);
  return r;
}

std::optional<priority_info> scheduler::get_priority_as(int caller_pid, int pid) const {
  if (caller_pid != pid) { // a caller's own pid is always visible to it
    const process *caller = procs_.find(caller_pid);
    const process *target = procs_.find(pid);
    if (!caller || !target || !detail::visible_to(*caller, *target, live_in(procs_)))
      return std::nullopt;
  }
  return get_priority(pid);
}

bool scheduler::set_priority_floor(int pid, int floor) {
  verify_pump_owner(*this, "scheduler::set_priority_floor");
  process *p = procs_.find(pid);
  if (!p)
    return false;
  p->priority_floor = floor;
  p->priority_floor_explicit = true;
  return true;
}

void scheduler::note_priority_clamped() {
  // The count is the record: state_exec has no log sink to tell once (gap G-5).
  ++priority_clamped_;
}

bool scheduler::post_control(int pid, control_cmd cmd) {
  // Any thread: queued, and applied at the top of the next step or run() iteration
  // (apply_controls), on the scheduler's thread. The posting thread may not read procs_, so an
  // unknown pid is found, and refused, there. An idle run() wakes (td 4.12). The wait is notified
  // under the lock: once the poster lets go of it, it touches the scheduler no more, so a
  // scheduler thread that applies this post may destroy the scheduler.
  std::lock_guard<std::mutex> lock(control_mutex_);
  controls_.emplace_back(pid, std::move(cmd));
  controls_waiting_.fetch_add(1, std::memory_order_release);
  if (destroying_)
    return false; // a done the destructor calls posted this: the destructor refuses it next
  idle_->notify();
  return true;
}

void scheduler::apply_controls() {
  std::vector<std::pair<int, control_cmd>> controls;
  {
    std::lock_guard<std::mutex> lock(control_mutex_);
    controls.swap(controls_); // still counted as waiting, each until it is applied or refused
  }
  chain_valid_ = false; // a query's time is no step's
  // One at a time, in the order posted (S0.7). A kill can throw (its locks' release, a tree
  // write's slots): the command that threw is refused, and the rest go back to the front of the
  // queue, ahead of what was posted since, before the exception propagates. None is lost.
  std::size_t next = 0;
  bool counted_out = false; // the command being applied no longer counts as waiting
  try {
    while (next < controls.size()) {
      auto &[pid, cmd] = controls[next++];
      counted_out = false;
      apply_control(pid, cmd, counted_out);
    }
  } catch (...) {
    if (!counted_out)
      controls_waiting_.fetch_sub(1, std::memory_order_release);
    refuse_control(controls[next - 1].second); // unless its done was called already
    if (next < controls.size()) {
      try { // back in the queue: still waiting
        std::lock_guard<std::mutex> lock(control_mutex_);
        controls_.insert(controls_.begin(), std::make_move_iterator(controls.begin() + next),
                         std::make_move_iterator(controls.end()));
      } catch (...) { // no memory to queue them again: refused rather than lost
        for (std::size_t i = next; i < controls.size(); ++i) {
          controls_waiting_.fetch_sub(1, std::memory_order_release);
          refuse_control(controls[i].second);
        }
      }
    }
    throw;
  }
}

void scheduler::apply_control(int pid, control_cmd &cmd, bool &counted_out) {
  // The command stops counting as waiting once its call is made, before its done hears what the
  // call returned (a query has no done); `counted_out` tells the batch it was.
  const auto settle = [this, &cmd, &counted_out](bool result) {
    controls_waiting_.fetch_sub(1, std::memory_order_release);
    counted_out = true;
    if (cmd.done && cmd.what != control_cmd::kind::query) {
      // Taken from the command first: a done that throws (against its contract) is not called
      // again by the refusal of the command that threw.
      const std::function<void(bool)> done = std::move(cmd.done);
      cmd.done = nullptr;
      done(result);
    }
  };
  bool applied = false;
  try {
    switch (cmd.what) {
    case control_cmd::kind::query:
      if (cmd.query)
        cmd.query(*this);
      break;
    case control_cmd::kind::set_priority:
      applied = set_priority(pid, cmd.value); // the host path, unchecked (design 7.4)
      break;
    case control_cmd::kind::kill:
      applied = kill(pid); // killed_by_user
      break;
    case control_cmd::kind::pause:
      applied = pause(pid);
      break;
    case control_cmd::kind::resume:
      applied = resume(pid);
      break;
    case control_cmd::kind::signal:
      applied = send_signal(pid, cmd.signal); // "SIGKILL" kills
      break;
    case control_cmd::kind::kill_owner:
      break; // S2b's pool.kill_owner posts only to async schedulers: refused here
    case control_cmd::kind::move:
      break; // Stage 3 (S3-Q7): the sync scheduler's processes never move: refused
    case control_cmd::kind::set_priority_as:
      break; // S2c (S2-Q8): a cross-group check posts only to async schedulers: refused here
    }
  } catch (...) {
    // A kill (or a SIGKILL) that throws has still killed its process (kill_process; R0-final), and
    // its done hears that. Any other command that throws is refused, done(false), by the batch.
    if (cmd.what == control_cmd::kind::kill || cmd.what == control_cmd::kind::signal) {
      const process *const p = procs_.find(pid);
      if (p && p->status == process_status::killed)
        settle(true);
    }
    throw;
  }
  settle(applied);
}

bool scheduler::set_max_steps(int pid, uint64_t max_steps) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_steps = max_steps;
  return true;
}

bool scheduler::set_max_time(int pid, double seconds) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_time = seconds;
  return true;
}

bool scheduler::set_max_memory(int pid, uint64_t bytes) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_memory = bytes;
  return true;
}

bool scheduler::set_max_messages(int pid, uint64_t count) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_messages = count;
  return true;
}

bool scheduler::set_max_message_bytes(int pid, uint64_t bytes) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_message_bytes = bytes;
  return true;
}

// ---------------------------------------------------------------------------
// Process info / query
// ---------------------------------------------------------------------------

process_info scheduler::make_info(const process &proc) const {
  process_info info;
  info.pid = proc.pid;
  info.name = proc.name;
  info.status = proc.status;
  info.priority = proc.priority;
  info.uid = proc.uid;
  info.gid = proc.gid;
  info.scope = process_scope(proc.root_path, proc.owner_root);
  info.owner = proc.owner;
  info.step_count = proc.step_count();
  fill_budget_usage(info, proc.state.stats);
  info.elapsed_time = proc.elapsed_time();
  info.current_memory = mem_tracker_.current_bytes(proc.pid);
  info.peak_memory = mem_tracker_.peak_bytes(proc.pid);
  info.heap_memory = proc.heap_bytes;
  info.heap_measurements = proc.heap_measurements;
  fill_async_usage(info, proc);
  info.max_memory = proc.max_memory;
  info.max_time = proc.max_time;
  info.message_count = proc.message_count;
  info.max_messages = proc.max_messages;
  info.message_bytes = proc.message_bytes;
  info.max_message_bytes = proc.max_message_bytes;
  info.parent_pid = proc.parent_pid;
  info.exit_error = proc.exit_error;
  info.exit_exception = proc.exit_exception;
  info.locks_held = proc.locks ? proc.locks->holds.size() : 0;
  info.effective_priority = reported_effective(proc, policy_);
  info.priority_floor = detail::floor_of(proc);
  if (proc.status == process_status::waiting) {
    if (proc.lock_waiting)
      info.waiting_on = "lock /" + detail::lock_home::waiting_key(proc);
    else if (const std::string *sends = channels_.empty() ? nullptr : channels_.parked_on(proc.pid);
             sends && parked_sender(proc, *sends))
      info.waiting_on = "send " + *sends; // IO-1: a sender parked on a full `wait` channel
    else if (proc.recv_path)
      info.waiting_on = "msg " + *proc.recv_path;
    else if (proc.wake_time)
      info.waiting_on = std::string("sleep");
    else if (proc.awaiting_frame)
      info.waiting_on = std::string("frame");
  }
  if (!handles_.empty())
    info.os = handles_.of(proc.pid);
  return info;
}

std::vector<process_info> scheduler::list_processes() const {
  std::vector<process_info> result;
  result.reserve(procs_.size());
  for (const auto &[pid, proc] : procs_.all()) {
    result.push_back(make_info(*proc));
  }
  // Sort by PID for deterministic ordering
  std::sort(result.begin(), result.end(),
            [](const process_info &a, const process_info &b) { return a.pid < b.pid; });
  return result;
}

std::optional<process_info> scheduler::get_process_info(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  return make_info(*it->second);
}

std::optional<value_t> scheduler::get_result(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  if (it->second->status != process_status::terminated)
    return std::nullopt;
  return it->second->exit_code;
}

std::optional<std::string> scheduler::get_exit_error(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  return it->second->exit_error;
}

std::optional<value_t> scheduler::get_exit_exception(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  return it->second->exit_exception;
}

void scheduler::raise_exit_exception(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end() || !it->second->exit_exception)
    return;
  throw dsl_exception(*it->second->exit_exception, it->second->exit_original);
}

bool scheduler::reap(int pid) {
  check_not_in_kernel("scheduler::reap");
  verify_pump_owner(*this, "scheduler::reap");
  if (pid == current_pid_) {
    // The process stepping now (its on_complete reaping it): erased once its step is over.
    const process *p = procs_.find(pid);
    if (!p || !is_finished(p->status))
      return false;
    reap_after_step_ = pid;
    return true;
  }
  return procs_.erase(pid);
}

std::unordered_map<int, value_t> scheduler::get_results() const {
  std::unordered_map<int, value_t> results;
  for (const auto &[pid, proc] : procs_.all()) {
    if (proc->status == process_status::terminated) {
      results[pid] = proc->exit_code;
    }
  }
  return results;
}

scheduler_stats scheduler::get_stats() const {
  scheduler_stats s;
  s.total_processes = static_cast<int>(procs_.size());
  s.total_steps = total_steps_;
  s.priority_clamped = priority_clamped_;
  for (const auto &[pid, proc] : procs_.all()) {
    switch (proc->status) {
    case process_status::running:
      ++s.running;
      break;
    case process_status::ready:
      ++s.ready;
      break;
    case process_status::paused:
      ++s.paused;
      break;
    case process_status::terminated:
      ++s.terminated;
      break;
    case process_status::killed:
      ++s.killed;
      break;
    case process_status::failed:
      ++s.failed;
      break;
    default:
      break;
    }
  }
  return s;
}

} // namespace cvc::state_exec

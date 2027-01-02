#include <algorithm>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_call.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/detail/priority.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>        // intrinsics_context (MC.7)
#include <cvc/state/state_exec/scheduler.h>         // max_alloc_bytes_from_state
#include <cvc/state/state_exec/state_value_codec.h> // snapshot / restore
#include <cvc/state/state_exec/stdlib.h>
#include <exception>
#include <iterator>
#include <new>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unordered_set>

namespace cvc::state_exec {

namespace {

// A whole number above 0, or nullopt (Stage S's slice_steps).
std::optional<uint64_t> parse_slice_steps(const std::string &s) {
  if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos || s.size() > 18)
    return std::nullopt;
  const uint64_t n = std::stoull(s);
  return n > 0 ? std::optional<uint64_t>(n) : std::nullopt;
}

// A number, read strictly (Stage S's slice_seconds): the whole of `s`, with nothing before or after
// it ("2ms" is not one), and not NaN; infinite is one. nullopt otherwise.
std::optional<double> parse_slice_seconds(const std::string &s) {
  if (s.empty() || std::isspace(static_cast<unsigned char>(s.front())))
    return std::nullopt;
  char *end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  if (end != s.c_str() + s.size() || std::isnan(v))
    return std::nullopt;
  return v;
}

// A whole number, 0 included, or nullopt (the ingress cap).
std::optional<std::size_t> parse_count(const std::string &s) {
  if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos || s.size() > 18)
    return std::nullopt;
  return static_cast<std::size_t>(std::stoull(s));
}

// state_exec.groups.ingress_cap's default (S2-Q10, Q14's name).
constexpr std::size_t kDefaultIngressCap = 65536;

// CVC_EXEC_SLICE_STEPS, read whenever a scheduler is made (no process-wide copy), so a test
// sets it for the schedulers it makes and whole suites run at 256 unchanged; 1 when unset or
// not a whole number above 0.
uint64_t slice_steps_knob() {
  const char *v = std::getenv("CVC_EXEC_SLICE_STEPS");
  return v ? parse_slice_steps(v).value_or(1) : 1;
}

// Free the reference cycles programs leaked, once enough piled up (heap.h), in `r`: the registry
// the scheduler's evaluation context has (the one it was given, S1.1, else its evaluator's own).
// Whether it collected.
bool collect_cycles_if_due(cycle_registry &r) {
  if (!cycle_collection_due(r))
    return false;
  collect_cycles(r);
  return true;
}

// CVC_EXEC_FUZZ (S2-Q15), read whenever a scheduler is made, as a lock manager reads it: the
// fuzzing of its ingress posts, or null when it is off.
std::unique_ptr<detail::lock_fuzz> ingress_fuzz_from_environment() {
  const std::uint64_t seed = detail::lock_fuzz_seed_from_environment();
  if (seed == 0)
    return nullptr;
  auto fuzz = std::make_unique<detail::lock_fuzz>();
  fuzz->seed.store(seed, std::memory_order_relaxed);
  return fuzz;
}

} // namespace

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

async_scheduler::async_scheduler(scheduling_policy policy)
    : policy_(policy), slice_steps_(slice_steps_knob()), slice_steps_default_(slice_steps_),
      evaluator_(builtins::make_default_environment()),
      procs_(policy != scheduling_policy::round_robin), wakeup_(std::make_shared<detail::wakeup>()),
      ingress_fuzz_(ingress_fuzz_from_environment()) {}

// A group's scheduler (S1.3): its global environment is its own scope over `base`. A program's
// `set` binds in its process's own run env (step_set_value's env->set), so nothing a program writes
// reaches `base`, which may be frozen and shared (the builtins).
async_scheduler::async_scheduler(scheduling_policy policy, environment_ptr base)
    : policy_(policy), slice_steps_(slice_steps_knob()), slice_steps_default_(slice_steps_),
      evaluator_(environment::extend(std::move(base))),
      procs_(policy != scheduling_policy::round_robin), wakeup_(std::make_shared<detail::wakeup>()),
      ingress_fuzz_(ingress_fuzz_from_environment()) {}

void async_scheduler::set_slice(std::uint64_t steps, double seconds) {
  set_slice_steps(steps);
  set_slice_seconds(seconds);
}

void async_scheduler::set_slice_steps(std::uint64_t steps) {
  slice_steps_ = steps ? steps : 1;
  slice_steps_set_ = true;
}

void async_scheduler::set_slice_seconds(double seconds) {
  slice_seconds_ = seconds > 0.0 ? seconds : 1e-3;
  slice_seconds_set_ = true;
}

void async_scheduler::refresh_slice() {
  // Read even with both slice settings given, for the long-step threshold: one settings lookup a
  // run loop then, a cost accepted (R2b S-m3).
  if (!watch_root_)
    return;
  const uint64_t seen = settings_changes_.version(watch_root_); // before the reads
  if (seen == slice_seen_)
    return;
  slice_seen_ = seen;
  // Each setting the scheduler wasn't given (set_slice_steps, set_slice_seconds) comes from the
  // tree. A key that is missing (never set, or deleted) or empty gives the default; a value that
  // is not one is refused, and the value in force stays.
  if (!slice_steps_set_) {
    const auto v = detail::setting_value(*watch_root_, "state_exec.slice_steps");
    if (!v || v->empty())
      slice_steps_ = slice_steps_default_;
    else if (const auto n = parse_slice_steps(*v)) // a whole number above 0
      slice_steps_ = *n;
  }
  if (!slice_seconds_set_) {
    const auto v = detail::setting_value(*watch_root_, "state_exec.slice_seconds");
    if (!v || v->empty())
      slice_seconds_ = 1e-3;
    else if (const auto s = parse_slice_seconds(*v)) // 0 or less: 1 ms, as in set_slice_seconds
      slice_seconds_ = *s > 0.0 ? *s : 1e-3;
  }
  // The long-step monitor's threshold (S2a.7, S2-Q11), by the same rules: state_exec.long_step_ms
  // when set (0 or less: off), else the default (set_long_step_default).
  const auto ms = detail::setting_value(*watch_root_, "state_exec.long_step_ms");
  if (!ms || ms->empty())
    long_step_tree_.reset();
  else if (const auto v = parse_slice_seconds(*ms))
    long_step_tree_ = *v > 0.0 ? *v / 1e3 : 0.0;
  long_step_seconds_ = long_step_tree_.value_or(long_step_default_);
  // The ingress cap (S2-Q10), unless set_ingress_cap was called: state_exec.groups.ingress_cap, a
  // whole number (0: none); missing or empty, 65536. Written under the ingress mutex, where a post
  // from another thread reads it.
  if (!ingress_cap_set_) {
    const auto v = detail::setting_value(*watch_root_, "state_exec.groups.ingress_cap");
    const std::optional<std::size_t> cap =
        !v || v->empty() ? std::optional<std::size_t>(kDefaultIngressCap) : parse_count(*v);
    if (cap) {
      std::lock_guard<std::mutex> lock(ingress_mutex_);
      ingress_cap_.store(*cap, std::memory_order_relaxed);
    }
  }
}

void async_scheduler::set_cycle_registry(cycle_registry *r) {
  registry_ = r;
  evaluator_.set_cycle_registry(r);
}

void async_scheduler::set_random_stream(random_stream *s) {
  random_ = s;
  evaluator_.context().random = s;
}

void async_scheduler::set_coverage(coverage_registry *r) {
  if (!r && !coverage_shard_)
    return; // never bound: nothing to unbind (and the evaluator's context stays as it is)
  merge_coverage();
  coverage_ = r;
  if (r && !coverage_shard_)
    coverage_shard_ = std::make_unique<coverage_shard>();
  coverage_shard_->follow(r ? &r->context_source() : nullptr); // its test, if any (ACV-8)
  evaluator_.context().coverage = r ? coverage_shard_.get() : nullptr;
  parser_defaults_.coverage = r; // what execute() and spawns parse with (submit_settings)
  submit_valid_ = false;
}

void async_scheduler::merge_coverage() {
  if (coverage_ && coverage_shard_)
    coverage_->merge(*coverage_shard_);
}

void async_scheduler::set_pid_source(std::shared_ptr<std::atomic<int>> source) {
  if (source) {
    // Above every pid issued here (process_table's insert rule): the own counter's, and every pid
    // in the table, which a source set before may have issued.
    int highest = pid_source_ ? 0 : next_pid_ - 1;
    for (const auto &[pid, p] : procs_.all())
      highest = std::max(highest, pid);
    const int first = source->load(std::memory_order_relaxed);
    if (first <= highest)
      throw std::invalid_argument("set_pid_source: the source's next pid " + std::to_string(first) +
                                  " is not above pid " + std::to_string(highest));
  } else if (pid_source_) {
    // Back to the own counter, above whatever the source issued.
    next_pid_ = std::max(next_pid_, pid_source_->load(std::memory_order_relaxed));
  }
  pid_source_ = std::move(source);
}

async_scheduler::pump_owner_scope::pump_owner_scope(async_scheduler &s) : s_(s), outer_() {
  // "No owner, or me" (S1-Q4): taken from unset with acquire, the handoff edge td 4.1 asks for.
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

async_scheduler::pump_owner_scope::~pump_owner_scope() {
  s_.pump_owner_.store(outer_, std::memory_order_release);
}

bool async_scheduler::pumped_elsewhere() const noexcept {
  const std::thread::id owner = pump_owner_.load(std::memory_order_relaxed);
  return owner != std::thread::id{} && owner != std::this_thread::get_id();
}

// Stage 2 (S2a.0): the notifier is the wakeup's, which the lock home's port shares (S2-Q2).
void async_scheduler::set_wake_notifier(detail::wake_notifier fn, void *ctx) {
  wakeup_->set_notifier(fn, ctx);
}

bool async_scheduler::has_wake_notifier() const noexcept { return wakeup_->has_notifier(); }

// The long-step monitor's settings (S2a.7, S2-Q11): its default threshold applies while the tree
// sets no state_exec.long_step_ms (refresh_slice).
void async_scheduler::set_long_step_sink(long_step_sink sink) { long_step_sink_ = std::move(sink); }

void async_scheduler::set_long_step_default(double seconds) {
  long_step_default_ = std::isfinite(seconds) && seconds > 0.0 ? seconds : 0.0;
  long_step_seconds_ = long_step_tree_.value_or(long_step_default_);
}

// The long-step monitor (S2a.7, S2-Q11). A step, or a run's window between two of its clock
// readings, that took longer than the threshold is counted, and reported to the sink with the
// native its last step applied ("(no native)" when none), at most once a minute per name. The name
// is copied only then. A sink that throws is dropped: the step goes on.
void async_scheduler::time_long_step(const process &proc, clock::time_point now) noexcept {
  const double seconds = std::chrono::duration<double>(now - long_window_).count();
  long_window_ = now;
  if (seconds <= long_step_seconds_)
    return;
  long_steps_.fetch_add(1, std::memory_order_relaxed);
  if (!long_step_sink_)
    return;
  try {
    std::string native = proc.state.native_site ? proc.state.native_site : "(no native)";
    const auto [last, first] = long_step_reported_.try_emplace(native, now);
    if (!first) {
      if (now - last->second < std::chrono::minutes(1))
        return;
      last->second = now;
    }
    long_step_sink_(native, seconds);
  } catch (...) {
  }
}

namespace {
// S1-Q4 (td 4.1): debug builds, or CVC_EXEC_VERIFY=1 (read as the scheduler is made,
// detail::pump_owner_verification), check the pump owner's rule in the public mutators. A call
// while another thread pumps is a host's race: it aborts.
void verify_pump_owner(const async_scheduler &s, const char *what) {
  if (s.verifies_pump_owner() && s.pumped_elsewhere()) {
    std::fprintf(stderr, "%s: %s\n", what, kPumpedElsewhereError);
    std::abort();
  }
}

// The next pid: from the shared source when there is one (td 4.5, B32), else the own counter.
int draw_pid(const std::shared_ptr<std::atomic<int>> &source, int &next) {
  return source ? source->fetch_add(1, std::memory_order_relaxed) : next++;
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

// Stage 3 (S3-Q7): process::on_end, taken from the process first so it runs once; one that
// throws is ignored (the end path goes on).
void run_on_end(process &p) noexcept {
  try {
    const std::function<void(const process &)> fn = std::move(p.on_end);
    p.on_end = nullptr;
    fn(p);
  } catch (...) {
  }
}

// Stage 3: a command posted on to the group its pid moved to (the moved-to map) keeps its done,
// called once, by whichever end settles or refuses it first.
struct forwarded_done {
  explicit forwarded_done(std::function<void(bool)> f) : fn(std::move(f)) {}
  void operator()(bool result) {
    if (!called.exchange(true, std::memory_order_acq_rel))
      fn(result);
  }
  std::function<void(bool)> fn;
  std::atomic<bool> called{false};
};

// Post `cmd` on to `to`: true once queued there. Refused (its handle closed), or a throw, its done
// hears false here; a target being destroyed queues it and refuses it itself.
bool post_on(const group_ref &to, int pid, control_cmd cmd) {
  std::shared_ptr<forwarded_done> done;
  try {
    if (cmd.done) {
      done = std::make_shared<forwarded_done>(std::move(cmd.done));
      cmd.done = [done](bool result) { (*done)(result); };
    }
    if (to.post_control(pid, std::move(cmd)))
      return true;
  } catch (...) {
    if (done)
      (*done)(false);
    else
      refuse_control(cmd);
    throw;
  }
  if (done)
    (*done)(false);
  return false;
}

// The commands that name a process, and so follow it across a move (not a query or kill_owner).
bool follows_pid(control_cmd::kind k) noexcept {
  return k != control_cmd::kind::query && k != control_cmd::kind::kill_owner;
}
} // namespace

async_scheduler::~async_scheduler() {
  // What its processes ran, counted for the registry before anything goes; nothing counts after.
  if (coverage_shard_) {
    merge_coverage();
    evaluator_.context().coverage = nullptr;
  }
  // No post reaches it through its router handle from here on, and the handle is done
  // (exec_router.h; group 0's teardown: an app's groups finished theirs in leave_router). What its
  // late queue held (a handle closed outside leave_router) is refused below with the ingress.
  std::vector<detail::route_entry> late = route_self_.close_for_good();
  home_.reset();
  // What the ingress holds, never applied (S2b.1): commands refused, done(false), each counted out
  // first; plain messages dropped and counted; router entries bounced to their homes (S2-Q10).
  // Taken under the lock, so a post that returned before the destruction began is seen. A done
  // that posts again (only a done may post to a scheduler being destroyed) is queued for refusal,
  // never applied, and refused by the next round here: the refusals iterate, and never nest,
  // however often a done posts again. A done that posts again every time it is refused never ends
  // this. Messages and router entries posted from here on are refused (post_message, post_route).
  std::vector<ingress_entry> left;
  {
    std::lock_guard<std::mutex> lock(ingress_mutex_);
    destroying_ = true;
    left.swap(ingress_);
    ingress_capped_ = 0;
  }
  for (detail::route_entry &e : late)
    left.emplace_back(std::in_place_type<detail::route_entry>, std::move(e));
  late.clear();
  while (!left.empty()) {
    for (ingress_entry &entry : left)
      refuse_entry(entry);
    left.clear();
    std::lock_guard<std::mutex> lock(ingress_mutex_);
    left.swap(ingress_);
  }
  if (router_) {
    // The remote waiters recorded here go with it (group 0's teardown; a group rehomed its own in
    // leave_router), and its processes leave the directory, which no reap will now erase.
    for (const auto &[key, records] : remote_waiters_)
      router_->note_remote_waiters(-static_cast<int>(records.size()));
    for (const auto &[pid, p] : procs_.all())
      router_->directory().remove(pid);
  }
}

void async_scheduler::set_lock_manager(std::shared_ptr<lock_manager> mgr, lock_attach attach) {
  if (home_)
    for (const auto &[pid, p] : procs_.all())
      if (p->locks && (!p->locks->holds.empty() || p->locks->ticket))
        throw std::logic_error("set_lock_manager: process " + std::to_string(pid) +
                               " holds or waits for a lock");
  // The port shares wakeup_, so a post ends a wait_for_work() (protocol 2.3). The new home is
  // attached before the old one goes, so a refused attach (lock_attach) leaves the scheduler its
  // home and manager. Both are attached meanwhile, which a manager allows; the old one is
  // destroyed here, before any other member (protocol 5.7).
  auto home =
      std::make_unique<detail::lock_home>(std::move(mgr), lock_ops_, policy_, wakeup_, attach);
  home_.swap(home);
  home.reset();
}

detail::lock_home *async_scheduler::locks() {
  if (!home_)
    home_ = std::make_unique<detail::lock_home>(std::make_shared<lock_manager>(), lock_ops_,
                                                policy_, wakeup_);
  return home_.get();
}

void async_scheduler::close_lock_port() {
  // Never through locks(), which would make a private home to close.
  if (has_lock_home())
    home_->port()->close();
}

void async_scheduler::keep_lock_expiries(clock::time_point now) {
  // As scheduler::keep_lock_expiries: no raw pointer outlives a pass that threw; each lock waiter
  // it had not yet timed out gets a deadline due `now`, back on the timer heap, so the next timer
  // pass expires it.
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

void async_scheduler::lock_waiting_pids(std::vector<int> &out) const {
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

bool async_scheduler::lock_ops_impl::park_lock(process &p) {
  if (p.status != process_status::ready && p.status != process_status::running)
    return false;
  if (p.status == process_status::running) // close the running slice, as receive_message does
    p.accumulated_time +=
        std::chrono::duration<double>(std::chrono::steady_clock::now() - p.last_run_start).count();
  s.procs_.set_status(p, process_status::waiting); // a lock waiter; its deadline a timer
  return true;
}

void async_scheduler::lock_ops_impl::ready_lock_waiter(process &p) {
  s.procs_.set_status(p, process_status::ready);
}

void async_scheduler::lock_ops_impl::relevel(process &p) { s.procs_.update(p); }

std::size_t async_scheduler::lock_ops_impl::lock_expired_count() const {
  return s.procs_.lock_expired_count();
}

void async_scheduler::lock_ops_impl::take_lock_expired(std::vector<process *> &out) {
  s.procs_.take_lock_expired(out);
}

process *async_scheduler::lock_ops_impl::find_process(int pid) { return s.procs_.find(pid); }

void async_scheduler::lock_ops_impl::for_each_process(const std::function<void(process &)> &fn) {
  for (const auto &[pid, p] : s.procs_.all())
    fn(*p);
}

// ---------------------------------------------------------------------------
// Process submission (same as sync scheduler)
// ---------------------------------------------------------------------------

int async_scheduler::execute(const std::string &script, const execute_options &opts) {
  check_not_in_kernel("async_scheduler::execute");
  verify_pump_owner(*this, "async_scheduler::execute");
  const int pid = draw_pid(pid_source_, next_pid_);
  const submit_settings *set = nullptr;
  process_ptr pp = make_submitted(pid, opts, set);
  process &proc = *pp;
  if (opts.dialect) {
    parse_options popts = set->parse;
    popts.dialect = *opts.dialect;
    proc.state = evaluator_.create_state(script, opts.env, popts);
  } else {
    proc.state = evaluator_.create_state(script, opts.env, set->parse);
  }
  proc.state.data_step_nodes = set->data_step_nodes;
  proc.state.stats.start();
  procs_.insert(std::move(pp));
  live_count_.fetch_add(1, std::memory_order_relaxed); // live_processes()
  if (router_) // the app's directory, from its creation until its reap (exec_router.h)
    router_->directory().add(pid, route_self_, opts.owner);
  return pid;
}

int async_scheduler::execute(const value_t &expr, const execute_options &opts) {
  check_not_in_kernel("async_scheduler::execute");
  verify_pump_owner(*this, "async_scheduler::execute");
  const int pid = draw_pid(pid_source_, next_pid_);
  const submit_settings *set = nullptr;
  process_ptr pp = make_submitted(pid, opts, set);
  process &proc = *pp;
  proc.state = evaluator_.create_state(expr, opts.env);
  proc.state.data_step_nodes = set->data_step_nodes;
  proc.state.stats.start();
  procs_.insert(std::move(pp));
  live_count_.fetch_add(1, std::memory_order_relaxed); // live_processes()
  if (router_) // the app's directory, from its creation until its reap (exec_router.h)
    router_->directory().add(pid, route_self_, opts.owner);
  return pid;
}

process_ptr async_scheduler::make_submitted(int pid, const execute_options &opts,
                                            const submit_settings *&set) {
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
  adopt_account(proc, opts.account); // its frame budget (an Ariadne mount's)
  proc.max_steps = opts.max_steps;
  proc.max_time = opts.max_time;
  proc.max_step_time = opts.max_step_time;
  proc.max_memory = opts.max_memory;
  proc.max_messages = opts.max_messages;
  proc.max_message_bytes = opts.max_message_bytes;
  if (opts.async_steps_per_cpu_ms && *opts.async_steps_per_cpu_ms >= 0.0)
    proc.async_steps_per_cpu_ms = opts.async_steps_per_cpu_ms;
  // No load_settings() here: the tree's settings as of this submission (submit_settings).
  set = &settings_for_submit();
  proc.max_alloc_bytes = set->max_alloc_bytes;
  proc.heap_check_steps = set->heap_check_steps;
  proc.signal_handlers = opts.signal_handlers;
  proc.on_complete = opts.on_complete;
  proc.rebind = opts.rebind; // Stage 3: movable (S3-Q5)
  proc.on_end = opts.on_end; // Stage 3: its end hook (S3-Q7)
  proc.create_time = std::chrono::steady_clock::now();
  return pp;
}

const async_scheduler::submit_settings &async_scheduler::settings_for_submit() {
  // Read from the tree on every submission, as before, but only when a setting under its
  // state_exec node may have changed since the last read (settings_changes): a write there, or
  // the node coming or going. A change still applies to the next submission.
  if (!watch_root_) {
    submit_ = submit_settings{kDefaultMaxAllocBytes, heap_options{}.check_steps, parser_defaults_,
                              data_defaults_.step_nodes};
    submit_valid_ = false;
    return submit_;
  }
  const uint64_t seen = settings_changes_.version(watch_root_); // before the reads
  if (submit_valid_ && seen == submit_seen_)
    return submit_;
  submit_.max_alloc_bytes = max_alloc_bytes_from_state(*watch_root_, {});
  submit_.heap_check_steps = heap_options_from_state(*watch_root_).check_steps;
  submit_.parse = parse_options_from_state(*watch_root_, {}, parser_defaults_);
  submit_.data_step_nodes = data_options_from_state(*watch_root_, {}, data_defaults_).step_nodes;
  submit_seen_ = seen;
  submit_valid_ = true;
  return submit_;
}

// ---------------------------------------------------------------------------
// Process selection (same logic as sync)
// ---------------------------------------------------------------------------

const process_ptr *async_scheduler::select_process() {
  if (policy_ == scheduling_policy::priority)
    return procs_.pick_first();
  return procs_.pick_round_robin(rr_index_);
}

// ---------------------------------------------------------------------------
// Step execution (same logic as sync)
// ---------------------------------------------------------------------------

async_scheduler::clock::time_point async_scheduler::now_for_step() {
  if (!chain_valid_) {
    chain_now_ = clock::now();
    chain_cpu_ = -1.0;
    chain_valid_ = true;
  }
  return chain_now_;
}

void async_scheduler::execute_process_step(const process_ptr &pp, uint64_t max_run) {
  process &proc = *pp;
  run_steps_ = 1;
  run_unchecked_ = 1;
  // Its frame budget is spent (an Ariadne mount's, frame_account): it waits for the next frame,
  // taking no step.
  if (proc.account && proc.account->spent() && park_for_account(proc))
    return;
  // Between steps: free the reference cycles programs leaked, once enough piled up (heap.h).
  // Checked every 64 steps: the check reads the registry's counters. The registry is the one its
  // evaluation context has: the one it was given (S1.1), else its evaluator's own. A run's later
  // steps are checked by step_run.
  exec_context &ctx = evaluator_.context();
  ctx.parkable = true; // its steps are its processes': a native call may park one
  if ((++cycle_check_ & 63) == 0 && collect_cycles_if_due(*ctx.registry))
    chain_valid_ = false;

  // Track which process is currently executing so intrinsics can query it (self/ps).
  current_pid_ = proc.pid;
  current_proc_ = &pp;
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
  // What the step charged its process, its own step and any on top (add_steps), for the run's
  // step budget (run_loop): read however the step ends, and before release_dead lets go of the
  // state.
  struct charge_guard {
    const process &p;
    uint64_t before;
    uint64_t &out;
    ~charge_guard() {
      const uint64_t after = p.state.stats.get_step_count();
      out = after > before ? after - before : 1;
    }
  } charged{proc, proc.state.stats.get_step_count(), step_charge_};

  // A process still reading its script (parser.step_tokens) takes signals and watch events once
  // the script is read: their handlers run on the evaluation stack, which doesn't exist yet. One
  // in the middle of deep-data work (data.step_nodes) takes them once that is done: the work's
  // call frame waits on top of the stack.
  const bool can_interrupt = !proc.in_signal_handler && !proc.in_watch_handler &&
                             !proc.state.reading && !proc.state.data_work;

  if (!proc.pending_signals.empty() && can_interrupt) {
    chain_valid_ = false;
    handle_signal(proc);
    return;
  }

  if (!proc.pending_watch_events.empty() && can_interrupt) {
    chain_valid_ = false;
    handle_watch_event(proc);
    return;
  }

  // One clock reading starts the step and serves every time budget of it (see scheduler.cpp).
  procs_.set_status(proc, process_status::running);
  const clock::time_point step_start = now_for_step();
  const double chained_cpu = chain_cpu_;
  chain_valid_ = false; // until this step ends plainly
  proc.last_run_start = step_start;
  // The long-step monitor (S2a.7) times the step, or the run's first window, from here.
  const bool timing = long_step_seconds_ > 0.0;
  if (timing)
    long_window_ = step_start;
  // Async calls that run inline in this step are charged as calls (3.8), not as the step.
  proc.step_async_wall = 0.0;
  proc.step_async_cpu = 0.0;

  // Arm the cooperative deadline for this step so an uncapped nested evaluator or a
  // long-running builtin aborts at the process's remaining time budget too — the same
  // guarantee the sync scheduler has (scheduler.cpp). max_time <= 0 means unlimited.
  std::optional<double> step_budget = proc.time_left(step_start);
  // §13.8 per-STEP cap: bound a SINGLE step's time too (fresh each step, never accumulates),
  // so a resident with total max_time == 0 still can't HANG the host's drain on an in-step loop. A
  // healthy step is far under the cap; a per-node DSL loop yields per step and is bounded by the
  // pump's own per-drain cap instead. Take the tighter of the two.
  if (proc.max_step_time > 0.0)
    step_budget = step_budget ? std::min(*step_budget, proc.max_step_time) : proc.max_step_time;
  eval_deadline_guard step_deadline(ctx, step_budget, step_start);
  // Bound what one native call in this step may allocate (see scheduler.cpp).
  // Armed only when it changes something (see scheduler.cpp).
  std::optional<eval_alloc_guard> step_alloc;
  if (proc.measures_heap() || proc.max_alloc_bytes != kDefaultMaxAllocBytes)
    step_alloc.emplace(
        ctx, proc.alloc_limit(
                 proc.max_memory > 0 ? mem_tracker_.current_bytes(proc.pid) + proc.heap_bytes : 0));
  const bool charge_cpu = proc.charges_cpu_time(step_start);
  double cpu0 = charge_cpu ? (chained_cpu >= 0.0 ? chained_cpu : thread_cpu_seconds()) : 0.0;
  // A run's kinds of step (Stage S): its seconds are split over them at its end.
  uint64_t read0 = 0, data0 = 0, async0 = 0, all0 = 0;
  if (max_run > 1) {
    read0 = proc.state.stats.steps(step_kind::read);
    data0 = proc.state.stats.steps(step_kind::data);
    async0 = proc.state.stats.steps(step_kind::async);
    all0 = proc.state.stats.get_step_count();
  }
  // A run's preemption (Stage S): from its first step on, a process made ready at a better level
  // than the runner's ends the run (process_table::begin_run), so a first step that readies one
  // (a msg-send to a parked better process) counts too. Over however the step ends.
  struct run_scope {
    detail::process_table *t;
    ~run_scope() {
      if (t)
        t->end_run();
    }
  } run_flag{max_run > 1 ? &procs_ : nullptr};
  if (max_run > 1)
    procs_.begin_run(proc);
  // One async_stackless_evaluator step, run to its end here: the step never suspends inside
  // (its coroutine form only yields after it), so it is called directly, with no coroutine
  // frame per step. With max_run above 1, the rest of a run follows on this step's guards.
  bool done = false;
  try {
    done = evaluator_.step_now(proc.state, ctx);
    if (max_run > 1 && !done)
      done = continue_run(proc, max_run, step_start, charged.before, charge_cpu, cpu0);
  } catch (const std::exception &e) {
    // A long step that threw is timed first, while its native's name holds (S2a.7).
    if (timing)
      time_long_step(proc, clock::now());
    // A signal or watch handler's uncaught exception is raised in the program where the handler
    // interrupted it (docs/STATE_EXEC_EXCEPTIONS.md 2.4), for the program's own try to catch.
    bool raised_in_program = false;
    if ((proc.in_signal_handler || proc.in_watch_handler) && proc.state.uncaught) {
      value_t exc = std::move(*proc.state.uncaught);
      proc.state.uncaught.reset();
      restore_from_signal(proc);
      evaluator_.raise(proc.state, std::move(exc));
      raised_in_program = !proc.state.uncaught;
    }
    if (!raised_in_program && proc.state.uncaught) {
      // An exception the program didn't catch ends it `failed`, with the exception kept for the
      // host (docs/STATE_EXEC_EXCEPTIONS.md 2.6).
      proc.accumulated_time +=
          std::chrono::duration<double>(std::chrono::steady_clock::now() - proc.last_run_start)
              .count();
      // A run ending here keeps its earlier steps' time in the process's stats (at slice 1 the
      // one step's is not charged, as before).
      if (run_steps_ > 1)
        proc.state.stats.add_step_time(
            std::chrono::duration<double>(clock::now() - step_start).count() -
            proc.step_async_wall);
      const auto *thrown = dynamic_cast<const dsl_exception *>(&e);
      fail_process(proc, *proc.state.uncaught, thrown ? thrown->original() : nullptr);
      return;
    }
    if (!raised_in_program) {
      // A runtime error thrown by a step — a throwing intrinsic (e.g. a channel-policy refusal)
      // or a bad-arg builtin — must NOT propagate out of the pump: it would escape sync_run() and
      // crash the host's per-frame drain loop. Mark the process killed with the reason
      // (mirroring the sync scheduler's runtime-error handling); a caller sweep reports a killed
      // process fail-safe. This is the async lane's analogue of the sync evaluator's
      // re-throw-to-caller, made drain-safe.
      proc.accumulated_time +=
          std::chrono::duration<double>(std::chrono::steady_clock::now() - proc.last_run_start)
              .count();
      // The step's deadline (max_time, or the per-step cap) cutting a long loop inside the step
      // is the process running out of time, reported as check_limits() reports it between steps.
      // A run ending here keeps its earlier steps' time in the process's stats (at slice 1 the
      // one step's is not charged, as before).
      if (run_steps_ > 1)
        proc.state.stats.add_step_time(
            std::chrono::duration<double>(clock::now() - step_start).count() -
            proc.step_async_wall);
      // A parked sender's wait that outlived its time limit ends it as the cap does (IO-1).
      const bool out_of_time =
          dynamic_cast<const wait_time_limit_exceeded *>(&e) != nullptr ||
          (dynamic_cast<const evaluation_timeout *>(&e) != nullptr && step_deadline.expired());
      kill_process(proc, out_of_time ? "time_limit_exceeded" : e.what());
      return;
    }
  }

  const clock::time_point now = clock::now();
  if (timing)
    time_long_step(proc, now); // the step, or the run's last window
  if (home_)
    home_->store_progress(now); // the home's last_progress, read by blocking_sinks (design 8.4)
  // A parking intrinsic (sleep / yield-frame / receive_message) already closed out this running
  // slice into accumulated_time and flipped status to `waiting`; accrue here only while still
  // running, so a parking step's slice is not double-counted (mirrors process::elapsed_time()'s own
  // status guard — previously the unconditional add booked the pre-park slice twice).
  if (proc.status == process_status::running)
    proc.accumulated_time += std::chrono::duration<double>(now - proc.last_run_start).count();
  double cpu1 = -1.0;
  if (charge_cpu) {
    cpu1 = thread_cpu_seconds();
    const double cpu = std::max(0.0, cpu1 - cpu0 - proc.step_async_cpu);
    if (run_steps_ > 1)
      proc.charge_cpu_time(cpu, run_steps_); // capped at run_steps_ steps' cap, in aggregate
    else
      proc.charge_cpu_time(cpu);
  }
  // Charge the step's time to what it was spent on (eval, read or data); a run's, split over its
  // steps' kinds by count (async steps are charged as calls, and their wall time is left out).
  const double secs =
      std::chrono::duration<double>(now - step_start).count() - proc.step_async_wall;
  if (run_steps_ > 1) {
    const evaluation_stats &st = proc.state.stats;
    const uint64_t read = st.steps(step_kind::read) - read0;
    const uint64_t data = st.steps(step_kind::data) - data0;
    const uint64_t async = st.steps(step_kind::async) - async0;
    const uint64_t all = st.get_step_count() - all0;
    const uint64_t eval = all > read + data + async ? all - read - data - async : 0;
    const uint64_t timed = read + data + eval;
    if (timed == 0) {
      proc.state.stats.add_step_time(secs);
    } else {
      proc.state.stats.add_step_time(step_kind::read, secs * double(read) / double(timed));
      proc.state.stats.add_step_time(step_kind::data, secs * double(data) / double(timed));
      proc.state.stats.add_step_time(step_kind::eval, secs * double(eval) / double(timed));
    }
  } else {
    proc.state.stats.add_step_time(secs);
  }
  // Its frame budget is charged what the step charged it, and the step's time (frame_account).
  if (proc.account) {
    const uint64_t after = proc.state.stats.get_step_count();
    proc.account->charge(after > charged.before ? after - charged.before : 1, secs);
  }
  // Heap accounting: take a finished measurement, start the next when due (heap.h).
  if (proc.measures_heap() || proc.state.heap_measured)
    heap_after_step(proc, step_alloc ? step_alloc->allocated() : 0,
                    mem_tracker_.current_bytes(proc.pid));

  if ((proc.in_signal_handler || proc.in_watch_handler) && proc.state.done) {
    restore_from_signal(proc);
    procs_.set_status(proc, process_status::ready);
    check_limits(proc, now);
    return;
  }

  check_limits(proc, now);
  if (proc.status == process_status::killed)
    return;

  if (done) {
    terminate_process(proc, proc.state.result); // runs on_complete: not the next step's time
  } else {
    if (proc.status == process_status::running) {
      // Only reset to ready if the intrinsic didn't change status (sleep/msg-recv set waiting).
      procs_.set_status(proc, process_status::ready);
    }
    // The step spent its frame budget: it waits for the next frame now, not at its next pick.
    if (proc.account && proc.status == process_status::ready && proc.account->spent()) {
      park_for_account(proc);
      return;
    }
    chain_now_ = now;
    chain_cpu_ = cpu1;
    chain_valid_ = true;
  }
}

// ---------------------------------------------------------------------------
// Stepping
// ---------------------------------------------------------------------------

void async_scheduler::drain(bool in_step) {
  // Posts from other homes' threads (wakes, relevels), first (protocol 5.9). The drain clears
  // the port's pending flag, so wait_for_work, which returns while it is set, never spins.
  if (home_ && home_->port_pending()) {
    home_->drain_port();
    chain_valid_ = false; // the posts are no step's time
  }
  // Cross-thread posts and settled calls, when there are any: the flag spares an empty ingress
  // the lock. A move control takes back what followed it (below), in the same drain.
  bool retake = false;
  for (bool take = ingress_pending_.load(std::memory_order_acquire); take;) {
    take = false;
    std::vector<ingress_entry> batch;
    std::vector<std::shared_ptr<async_call>> finished;
    {
      std::lock_guard<std::mutex> lock(ingress_mutex_);
      if (!retake) {
        batch.swap(ingress_);
        finished.swap(completions_);
        ingress_capped_ = 0; // the batch is out of the queue: the cap counts what is posted next
        requeued_ = requeued_calls_ = 0;
        ingress_pending_.store(false, std::memory_order_relaxed);
      } else {
        // Only what the move's split put back (less what its detach carried away): a post since
        // waits for the next drain, so a done that posts again never keeps this one going
        // (skeptic1 N-1).
        // Room for both first, so nothing has moved when an allocation fails (skeptic2 N-6): the
        // entries then stay queued, and the next drain takes them.
        const std::size_t k = std::min(requeued_, ingress_.size());
        const std::size_t kc = std::min(requeued_calls_, completions_.size());
        batch.reserve(k);
        finished.reserve(kc);
        const auto front = [](auto &from, auto &to, std::size_t n) {
          to.assign(std::make_move_iterator(from.begin()),
                    std::make_move_iterator(from.begin() + static_cast<std::ptrdiff_t>(n)));
          from.erase(from.begin(), from.begin() + static_cast<std::ptrdiff_t>(n));
        };
        front(ingress_, batch, k);
        front(completions_, finished, kc);
        std::size_t capped = 0; // out of the queue again: no longer against the cap
        for (const ingress_entry &e : batch)
          if (std::holds_alternative<posted_message>(e))
            ++capped;
          else if (const auto *r = std::get_if<detail::route_entry>(&e))
            capped += r->what == detail::route_entry::kind::send && !r->uncapped ? 1 : 0;
        ingress_capped_ -= std::min(ingress_capped_, capped);
        requeued_ = requeued_calls_ = 0;
        ingress_pending_.store(!ingress_.empty() || !completions_.empty(),
                               std::memory_order_relaxed);
      }
      retake = false;
      // The batch's commands stay counted as waiting, each until it is applied or refused.
    }
    chain_valid_ = false;
    // On the scheduler thread now: delivering mutates process state, which is safe here (no
    // other thread touches the scheduler). The ordered queue first (S2b.1): messages, commands
    // and router entries in the order they were posted, a message with no waiter falling into the
    // per-path pending FIFO, exactly as an on-thread msg-send would; then the settled calls. One
    // at a time: a delivery, a call's finish or a kill can throw (a tree write's slots), and what
    // was not yet applied then goes back to the ingress before the exception propagates (S0.7).
    std::size_t m = 0, f = 0;
    bool counted_out = false; // the command being applied no longer counts as waiting
    try {
      while (m < batch.size()) {
        counted_out = false;
        carry_commands_ = true;
        // Stage 3 (R3-mid C-2): before a move control, what follows it goes back to the front of
        // the queue (still counted as waiting), so the detach carries the moved pid's commands
        // behind its adopt, in order; this drain then takes back what is left of it (N-1).
        if (const posted_control *c = std::get_if<posted_control>(&batch[m]);
            c && c->cmd.what == control_cmd::kind::move && m + 1 < batch.size()) {
          if (requeue_ingress(batch, m + 1, finished, f, true)) {
            batch.erase(batch.begin() + static_cast<std::ptrdiff_t>(m) + 1, batch.end());
            finished.clear();
            take = retake = true;
          } else {
            // No memory to put them back: the batch is applied whole, and the detach carries no
            // queued command, so the pid's commands behind the move here, forwarded as they come,
            // are not overtaken by later ones carried with the adopt (skeptic round 3, R3-N1).
            carry_commands_ = false;
          }
        }
        apply_entry(batch[m++], counted_out);
      }
      while (f < finished.size())
        finish_async_call(finished[f++]);
    } catch (...) {
      // The entry or call that threw is not put back (it may have half happened), and is counted.
      if (f > 0)
        ingress_counts_.throw_dropped.fetch_add(1, std::memory_order_relaxed);
      else if (m > 0)
        entry_threw(batch[m - 1], counted_out);
      requeue_ingress(batch, m, finished, f);
      throw;
    }
  }
  if (!async_calls_.empty()) {
    charge_async_calls(in_step ? now_for_step() : clock::now());
    chain_valid_ = false;
  }
  // Sleepers and timed waits ((await f seconds)) that are due wake, on the heap's deadlines; lock
  // waits whose deadline passed time out.
  if (procs_.timed_count() > 0) {
    const clock::time_point now = in_step ? now_for_step() : clock::now();
    if (procs_.timer_due(now)) {
      try {
        if (procs_.wake_due(now, &lock_expired_) > 0) {
          chain_valid_ = false; // the wakes are no step's time
          // A timed wait on a key homed elsewhere that ran out unsubscribes at its home (S2b.4).
          if (remote_timed_waits_ > 0)
            sweep_remote_waits();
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
}

int async_scheduler::step_once() {
  // A step drains the ingress first (the check is drain_ingress's, as it always was: a step
  // used to begin by calling it).
  check_not_in_kernel("async_scheduler::drain_ingress");
  // Apply any cross-thread post_message() deliveries on THIS (scheduler) thread, wake sleeping
  // processes whose deadline has passed, then poll watched paths: once a step.
  drain(true);
  poll_watches();
  step_charge_ = 0;
  last_poll_pid_ = -1;
  const process_ptr *pp = select_process();
  if (!pp)
    return 0;
  // A process its own on_complete reaped goes once its step is over, however the step ends.
  struct reap_guard {
    detail::process_table &procs;
    int &pid;
    exec_router *router; // the directory: a reap erases its entry (exec_router.h)
    ~reap_guard() {
      if (pid >= 0) {
        procs.erase(pid);
        if (router)
          router->directory().remove(pid);
        pid = -1;
      }
    }
  } reap_deferred{procs_, reap_after_step_, router_};
  process &picked = **pp; // the table may grow during the step; the process stays until the reap
  execute_process_step(*pp);
  ++total_steps_;
  note_poll(picked);
  return 1;
}

void async_scheduler::note_poll(const process &proc) noexcept {
  last_poll_pid_ = proc.pid;
  last_poll_.steps = std::max<uint64_t>(1, step_charge_);
  last_poll_.wait = poll_wait::none;
  switch (proc.status) {
  case process_status::terminated:
    last_poll_.state = poll_state::done;
    break;
  case process_status::killed:
  case process_status::failed:
    last_poll_.state = poll_state::trapped;
    break;
  case process_status::waiting:
    last_poll_.state = poll_state::waiting;
    last_poll_.wait = proc.lock_waiting     ? poll_wait::lock
                      : proc.recv_path      ? poll_wait::message
                      : proc.wake_time      ? poll_wait::timer
                      : proc.awaiting_frame ? poll_wait::frame
                                            : poll_wait::other;
    break;
  case process_status::paused: // paused by a handler or a control during its step
    last_poll_.state = poll_state::waiting;
    last_poll_.wait = poll_wait::other;
    break;
  case process_status::ready:
  case process_status::running:
    last_poll_.state = poll_state::sliced;
    break;
  }
}

bool async_scheduler::continue_run(process &proc, uint64_t max_run, clock::time_point start,
                                   uint64_t count0, bool charge_cpu, double cpu0) {
  // A run's limits (td 4.4, S2-Q12). Every step: its process still running (a park, a kill, a
  // pause or the end change that), max_steps, the message limits, a post from another thread, a
  // stop, a reap, a better priority level made ready, a pending signal or watch event. At one clock
  // reading after the run's steps 2, 4, 8 and 16, then every 16th (a data step costs 0.05-0.4 ms,
  // so a costly run is read early): slice_seconds when the run loop has a time budget (a run on
  // steps alone, as a deterministic pump gives, ends on steps only), the run loop's budget, charged
  // as the steps since its last check, the process's time (both halves of max_time: nothing else
  // cuts a run of plain steps, since the deadline guard is only checked inside a native), a due
  // timer, a due charge of an async call in flight (the drain charges it). A process with
  // max_memory or max_step_time never runs more than one step (step_run).
  const bool timed = run_budget_ != nullptr && slice_seconds_ < 1e300;
  const auto slice = std::chrono::duration<double>(timed ? slice_seconds_ : 0.0);
  // The run's preemption flag was cleared before its first step (execute_process_step).
  // The run loop checked its budget before the pick; the steps after the last check here go to
  // its next one, however the run ends.
  uint64_t checked = 0;
  struct leftover {
    uint64_t &out;
    const uint64_t &steps;
    const uint64_t &checked;
    ~leftover() { out = steps > checked ? steps - checked : 1; }
  } unchecked{run_unchecked_, run_steps_, checked};
  bool done = false;
  // The run counts what its steps charged (run_loop's rule): an engine's slice or an inline call
  // charges more than its one step.
  while (proc.step_count() - count0 < max_run && proc.status == process_status::running) {
    if (proc.max_steps > 0 && proc.step_count() >= proc.max_steps)
      break;
    // The message limits, as exact as max_steps: check_limits kills at them after every step at
    // slice 1, and msg-send only counts, so a run that went on would send past them.
    if ((proc.max_messages > 0 && proc.message_count >= proc.max_messages) ||
        (proc.max_message_bytes > 0 && proc.message_bytes >= proc.max_message_bytes))
      break;
    if (ingress_pending_.load(std::memory_order_relaxed) || (home_ && home_->port_pending()))
      break;
    if (stop_requested_.load(std::memory_order_relaxed) || reap_after_step_ >= 0 ||
        procs_.preempted())
      break;
    if (!proc.pending_signals.empty() || !proc.pending_watch_events.empty())
      break;
    // Its frame budget (frame_account): spent already, or its steps used up by this run's.
    if (proc.account) {
      const frame_account &a = *proc.account;
      const uint64_t ms = a.max_steps.load(std::memory_order_relaxed);
      if (a.spent() ||
          (ms > 0 && a.steps.load(std::memory_order_relaxed) + (proc.step_count() - count0) >= ms))
        break;
    }
    const uint64_t n = run_steps_;
    if ((n & 15) == 0 || n == 2 || n == 4 || n == 8) {
      const clock::time_point t = clock::now();
      // The long-step monitor's window (S2a.7): the steps since its last reading.
      if (long_step_seconds_ > 0.0)
        time_long_step(proc, t);
      if (timed && t - start >= slice)
        break;
      if (run_budget_ && run_budget_->spent(t, n - checked))
        break;
      if (proc.account) { // its frame budget's seconds, used up by this run's
        const double mt = proc.account->max_seconds.load(std::memory_order_relaxed);
        if (mt > 0.0 && proc.account->seconds.load(std::memory_order_relaxed) +
                                std::chrono::duration<double>(t - start).count() >=
                            mt)
          break;
      }
      checked = n;
      if (proc.max_time > 0.0) {
        if (!charge_cpu) {
          // max_time's first half ran out since the run began: its CPU is charged from the next
          // pick on, which needs a reading at a step's start.
          if (proc.charges_cpu_time(t))
            break;
        } else {
          // What the run would charge if it ended now (execute_process_step's charge), against
          // the second half.
          const double cpu = std::max(0.0, thread_cpu_seconds() - cpu0 - proc.step_async_cpu);
          if (proc.cpu_time_charged +
                  std::min(cpu, static_cast<double>(run_steps_) * proc.max_time / 32.0) >=
              0.5 * proc.max_time)
            break;
        }
      }
      if (procs_.timed_count() > 0 && procs_.timer_due(t))
        break;
      if (!async_calls_.empty()) {
        // A charge of a call in flight that is due: its timeout, or the charge beat of a process
        // with a limit, counted from the drain at the run's pick (next_call_charge passes over
        // the calls of ended processes). A call merely in flight, unlimited, runs on.
        const std::optional<clock::time_point> due = next_call_charge(start);
        if (due && *due <= t)
          break;
      }
    }
    ++run_steps_; // first: a step that throws counts too, as at one step a pick
    done = evaluator_.step_now(proc.state, evaluator_.context());
    if (done)
      break;
  }
  return done;
}

int async_scheduler::step_run(uint64_t budget) {
  // step_once's drain, watch poll and pick, then a run of the picked process.
  check_not_in_kernel("async_scheduler::drain_ingress");
  drain(true);
  poll_watches();
  step_charge_ = 0;
  last_poll_pid_ = -1;
  const process_ptr *pp = select_process();
  if (!pp)
    return 0;
  struct reap_guard {
    detail::process_table &procs;
    int &pid;
    exec_router *router; // the directory: a reap erases its entry (exec_router.h)
    ~reap_guard() {
      if (pid >= 0) {
        procs.erase(pid);
        if (router)
          router->directory().remove(pid);
        pid = -1;
      }
    }
  } reap_deferred{procs_, reap_after_step_, router_};
  // A process with a per-step cap keeps one step a pick (its guard is per step), and so does one
  // with max_memory: its heap is measured and charged step by step (heap_after_step), and a run
  // would let a short action allocate past its budget before any measurement began.
  const uint64_t max_run = (*pp)->max_step_time > 0.0 || (*pp)->max_memory > 0
                               ? 1
                               : std::min<uint64_t>(slice_steps_, std::max<uint64_t>(1, budget));
  // However the run ends, its steps count: the scheduler's total, and the 64-step cycle check.
  struct count_run {
    async_scheduler &s;
    ~count_run() {
      s.total_steps_ += s.run_steps_;
      s.cycle_check_ += static_cast<uint32_t>(s.run_steps_ - 1);
    }
  } counted{*this};
  const uint32_t first = cycle_check_ + 1; // the count execute_process_step checks at
  process &picked = **pp; // the table may grow during the run; the process stays until the reap
  execute_process_step(*pp, max_run);
  note_poll(picked);
  // The run's later steps: when the count passed a multiple of 64 after its first step, the check
  // the step there would have made is made now, between picks. (A run of 64 or more always passes
  // one, so a process that runs on is checked every run, never skipped.)
  const uint32_t last = first + static_cast<uint32_t>(run_steps_ - 1);
  if ((first >> 6) != (last >> 6) && collect_cycles_if_due(*evaluator_.context().registry))
    chain_valid_ = false;
  return 1;
}

task<int> async_scheduler::step() {
  chain_valid_ = false;
  co_return step_once();
}

uint64_t async_scheduler::run_loop(std::optional<uint64_t> max_steps,
                                   std::optional<double> max_time) {
  // As the sync scheduler's run (td B17): a stop() from before this run is discarded, and one
  // made once is_running() reads true is seen.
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
  uint64_t steps = 0;
  // max_time is a time_budget: the run's own time, not time its thread spent descheduled (a
  // per-frame pump on a loaded machine still finishes a quick action within its frame).
  std::optional<time_budget> budget;
  if (max_time) {
    budget.emplace(*max_time);
    budget->start();
  }

  // Stage S: the tree's slice settings, when they may have changed; runs see the run's budget.
  refresh_slice();
  run_budget_ = budget ? &*budget : nullptr;
  run_unchecked_ = 1;
  struct budget_end {
    time_budget *&b;
    ~budget_end() { b = nullptr; }
  } end_of_budget{run_budget_};

  uint64_t taken = 0;
  // Acquire, as the sync run's: an owner may destroy the scheduler once a stopped run returns.
  while (!stop_requested_.load(std::memory_order_acquire) && has_runnable()) {
    if (max_steps && steps >= *max_steps)
      break;
    // A check per pick; after a run, it stands for the run's steps since its last clock reading.
    if (budget && budget->spent(now_for_step(), run_unchecked_))
      break;
    run_unchecked_ = 1; // an idle iteration ran nothing more
    // A pick counts what it charged its process (run()'s note), an idle iteration one. At
    // slice_steps 1 a pick is today's step_once; above it, a run (step_run) within what is left of
    // the run's step budget.
    const int picked =
        slice_steps_ > 1 ? step_run(max_steps ? *max_steps - steps : ~uint64_t{0}) : step_once();
    const uint64_t charged = picked ? std::max<uint64_t>(1, step_charge_) : 0;
    taken += charged;
    steps += std::max<uint64_t>(1, charged);
  }
  // The idle collection (S1.1): a group's registry is collected only by its own steps, and an idle
  // group takes none, so a run that leaves nothing runnable collects when one is due. The due
  // rule's 1 s throttle after an exit is enough: a fork-join pool pumps an idle group every frame,
  // and an unthrottled rule would walk the whole registry each frame an Ariadne action ends.
  if (registry_ && !has_runnable() && cycle_collection_due(*registry_))
    collect_cycles(*registry_);

  // The pump's report (S2-Q4): what the run left, which a pool's release (or a host batch's wait)
  // reads instead of the scheduler. Computed only while a wake notifier is installed, for those
  // readers: with none it is left as it was and the run loop is master's (R2b S-m2: the timer peek
  // below pops stale heap entries). The deadline is the earliest work no post announces: the
  // earliest live timer (precise, as wait_for_work keeps it), the calls' next timeout or charge,
  // the frame waiters' beat (a coarse 1 ms, as Exec.run's), and the idle collection falling due.
  // The clock is read only for a beat.
  if (wakeup_->has_notifier())
    fill_run_report();
  // Published info (S2-Q9): every run loop of a scheduler in an app's routing, whichever driver
  // ran it.
  if (router_)
    publish_info();
  return taken;
}

void async_scheduler::fill_run_report() {
  run_report_.runnable = has_runnable();
  run_report_.best_runnable = procs_.best_runnable();
  run_report_.awaiting_frame = procs_.awaiting_count() > 0;
  clock::time_point next = clock::time_point::max();
  bool precise = false;
  if (procs_.timed_count() > 0) {
    if (const std::optional<clock::time_point> timer = procs_.next_timer()) {
      next = *timer;
      precise = true;
    }
  }
  const auto coarse = [&next, &precise](clock::time_point t) {
    if (t < next) {
      next = t;
      precise = false;
    }
  };
  if (!async_calls_.empty() || procs_.awaiting_count() > 0) {
    const clock::time_point now = clock::now();
    if (!async_calls_.empty()) {
      if (const std::optional<clock::time_point> charge = next_call_charge(now))
        coarse(*charge);
    }
    if (procs_.awaiting_count() > 0)
      coarse(now + std::chrono::milliseconds(1));
  }
  if (registry_) {
    if (const std::optional<clock::time_point> due = cycle_collection_due_at(*registry_))
      coarse(*due);
  }
  run_report_.next_deadline = next;
  run_report_.precise = precise;
}

task<std::unordered_map<int, value_t>> async_scheduler::run(std::optional<uint64_t> max_steps,
                                                            std::optional<double> max_time) {
  run_loop(max_steps, max_time);
  co_return get_results();
}

int async_scheduler::sync_step() {
  chain_valid_ = false;
  return step_once();
}

std::unordered_map<int, value_t> async_scheduler::sync_run(std::optional<uint64_t> max_steps,
                                                           std::optional<double> max_time) {
  run_loop(max_steps, max_time);
  return get_results();
}

uint64_t async_scheduler::sync_run_steps(std::optional<uint64_t> max_steps,
                                         std::optional<double> max_time) {
  return run_loop(max_steps, max_time);
}

void async_scheduler::stop() {
  // Any thread. No notify: the run loop never waits (wait_for_work is the driver's).
  stop_requested_.store(true, std::memory_order_release);
}

bool async_scheduler::has_runnable() const { return procs_.runnable_count() > 0; }

std::optional<async_scheduler::clock::time_point>
async_scheduler::next_call_charge(clock::time_point now) const {
  // When the next drain has work for the calls in flight: the earliest registration timeout
  // (async_call::past_timeout), and, while a call runs for a process with a step or time limit,
  // the next charge (3.8), which may find the limit reached: a kernel that never checks
  // cancelled() is charged its run time as CPU time, so only a drain stops it. A driver that
  // only drains while nothing is runnable keeps budgets and timeouts current this way.
  // A call whose process ended (an abandoned future) or is gone is no drain's to charge or time
  // out (charge_async_calls passes it over), so it must not end the wait either: the wait would
  // return at once, again and again, until its kernel ended.
  constexpr auto kChargeBeat = std::chrono::milliseconds(1);
  std::optional<clock::time_point> next;
  for (const std::shared_ptr<async_call> &call : async_calls_) {
    if (call->finished())
      continue;
    const process *proc = procs_.find(call->pid());
    if (!proc || is_finished(proc->status))
      continue;
    // When past_timeout holds, none for a timeout it never reaches (NaN, infinite).
    if (const std::optional<clock::time_point> timeout = call->timeout_point())
      next = std::min(next.value_or(clock::time_point::max()), *timeout);
    if (proc->max_time > 0.0 || proc->max_steps > 0)
      next = std::min(next.value_or(clock::time_point::max()), now + kChargeBeat);
  }
  return next;
}

bool async_scheduler::wait_for_work(clock::time_point deadline) {
  check_not_in_kernel("async_scheduler::wait_for_work");
  // The calls' next charge or timeout, from when the wait began (the beat must not move on with
  // each wake-up of the loop below).
  const std::optional<clock::time_point> charge =
      async_calls_.empty() ? std::nullopt : next_call_charge(clock::now());
  for (;;) {
    if (procs_.runnable_count() > 0 || ingress_pending_.load(std::memory_order_acquire) ||
        (home_ && home_->port_pending()))
      return true;
    const std::optional<clock::time_point> timer = procs_.next_timer();
    const clock::time_point now = clock::now();
    if (timer && *timer <= now)
      return true;
    if (charge && *charge <= now)
      return true;
    if (now >= deadline)
      return false;
    clock::time_point until = timer ? std::min(*timer, deadline) : deadline;
    if (charge)
      until = std::min(until, *charge);
    // A sleeper's or timed wait's deadline is kept precisely; the others need not be.
    const bool precise = timer && *timer == until;
    // Announce the wait, then look at the ingress once more: a post either lands before this
    // look (seen here) or sees idle_waiting_ and notifies (both sides are seq_cst). A lock post
    // notifies whatever idle_waiting_ says (protocol 2.3): one this look misses ends the wait.
    idle_waiting_.store(true, std::memory_order_seq_cst);
    if (!ingress_pending_.load(std::memory_order_seq_cst) && !(home_ && home_->port_pending())) {
      // S2-Q2: a scheduler with a notifier (a pool's group) is woken through it, never waited on
      // here; a probe whose deadline has passed returned above. The notifier takes every post's
      // signal, so in a release build this wait lasts to `until` whatever is posted.
      assert(!wakeup_->has_notifier() && "wait_for_work: the scheduler has a wake notifier");
      wakeup_->wait_until(until, precise);
    }
    idle_waiting_.store(false, std::memory_order_relaxed);
  }
}

bool async_scheduler::wait_for_work(double seconds) {
  return wait_for_work(detail::time_after(clock::now(), seconds));
}

void async_scheduler::notify_work() {
  // CVC_EXEC_FUZZ (S2-Q15): a yield between the post's push and its wake, under the ingress mutex.
  // (lock_home.h's points are frozen; the draw is a lock post's, which it only mixes in.)
  if (ingress_fuzz_)
    detail::lock_fuzz_point(ingress_fuzz_.get(), detail::lock_fuzz_at::post_exit);
  // A wait in progress is notified, as is a notifier whatever idle_waiting_ says (S2-Q2): a
  // pool's group is woken by every post.
  if (idle_waiting_.load(std::memory_order_seq_cst) || wakeup_->has_notifier())
    wakeup_->notify();
}

// ---------------------------------------------------------------------------
// Cooperative sleep + inter-process messaging (parity with the sync scheduler;
// bodies mirror scheduler.cpp so the intrinsics behave identically on either).
// ---------------------------------------------------------------------------

bool async_scheduler::sleep(int pid, double seconds) {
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

bool async_scheduler::yield_frame(int pid) {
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
  proc.awaiting_frame = true;
  procs_.set_status(proc, process_status::waiting); // among the frame waiters
  return true;
}

void async_scheduler::adopt_account(process &proc, const std::shared_ptr<frame_account> &a) {
  proc.account = a;
  if (!a)
    return;
  for (const std::weak_ptr<frame_account> &w : accounts_)
    if (!w.owner_before(a) && !a.owner_before(w))
      return; // noted already
  std::erase_if(accounts_, [](const std::weak_ptr<frame_account> &w) { return w.expired(); });
  accounts_.push_back(a);
}

bool async_scheduler::park_for_account(process &proc) {
  if (proc.status != process_status::ready && proc.status != process_status::running)
    return false;
  if (proc.status == process_status::running)
    proc.accumulated_time +=
        std::chrono::duration<double>(clock::now() - proc.last_run_start).count();
  proc.awaiting_frame = true;
  procs_.set_status(proc, process_status::waiting); // among the frame waiters, as yield_frame's
  proc.account->held.store(true, std::memory_order_relaxed);
  proc.account->holds.fetch_add(1, std::memory_order_relaxed);
  chain_valid_ = false; // the park is no step's time
  return true;
}

int async_scheduler::wake_awaiting() {
  // A new frame for every frame budget (frame_account) first, so the processes parked for theirs
  // run again; an account no process holds any more goes.
  for (auto it = accounts_.begin(); it != accounts_.end();) {
    if (const std::shared_ptr<frame_account> a = it->lock()) {
      a->new_frame();
      ++it;
    } else {
      it = accounts_.erase(it);
    }
  }
  std::vector<process *> list;
  list.swap(woken_);
  procs_.take_awaiting(list);
  for (process *proc : list) {
    proc->awaiting_frame = false;
    procs_.set_status(*proc, process_status::ready);
  }
  const int woken = static_cast<int>(list.size());
  list.clear();
  woken_.swap(list);
  return woken;
}

process *async_scheduler::park_receiver(int pid, const std::string &path) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return nullptr;
  auto &proc = *it->second;
  if (proc.status != process_status::ready && proc.status != process_status::running)
    return nullptr;
  if (proc.status == process_status::running) {
    auto now = std::chrono::steady_clock::now();
    proc.accumulated_time += std::chrono::duration<double>(now - proc.last_run_start).count();
  }
  // A wait left from before (a remote one whose end no check saw) is over: this is a new one.
  if (!remote_waits_.empty())
    end_remote_wait(pid);
  proc.recv_path = path;
  proc.recv_deadline.reset();
  // A delivery from another group names the wait it is for (deliver_to). Drawn from one count
  // per scheduler, so the lowest is the earliest wait (a requeue's next local waiter, S2b.0a).
  proc.recv_seq = ++recv_clock_;
  procs_.set_status(proc, process_status::waiting); // indexed under its channel
  return &proc;
}

bool async_scheduler::receive_message(int pid, const std::string &path) {
  check_not_in_kernel("async_scheduler::receive_message");
  process *const proc = park_receiver(pid, path);
  if (!proc)
    return false;
  if (routing_on())
    subscribe_if_remote(*proc, path); // S2b.4: a key homed elsewhere
  return true;
}

bool async_scheduler::receive_message_until(int pid, const std::string &path, double seconds) {
  check_not_in_kernel("async_scheduler::receive_message");
  process *const parked = park_receiver(pid, path);
  if (!parked)
    return false;
  process &proc = *parked;
  proc.recv_deadline = detail::time_after(std::chrono::steady_clock::now(), seconds);
  procs_.update(proc); // a timer for the deadline
  if (routing_on())
    subscribe_if_remote(proc, path); // with the deadline, which its home skips a record past
  return true;
}

int async_scheduler::deliver_to_receivers(const std::string &path, const value_t &msg) {
  check_not_in_kernel("async_scheduler::deliver_to_receivers");
  // S2b.4: a key homed in another group goes there as a send (exec_router.h), refused at its cap.
  if (group_ref home; routing_on() && homed_elsewhere_slow(path, &home)) {
    detail::route_entry e;
    e.what = detail::route_entry::kind::send;
    e.key = path;
    e.value = msg;
    return post_routed(std::move(home), std::move(e)) > 0 ? 0 : -1;
  }
  return deliver_home(path, msg, false, /*tee=*/true);
}

int async_scheduler::deliver_home(const std::string &path, const value_t &msg, bool uncapped,
                                  bool tee) {
  // IO-1: a key with a policy or an end (channel_flow.h); none for every other key.
  detail::channel_table::entry *const flow = channels_.empty() ? nullptr : channels_.find(path);
  if (flow && flow->closed && !uncapped) {
    ++flow->dropped; // a host's post, or another group's send, to a closed channel
    return 0;
  }
  if (!flow && !uncapped && !channels_.empty() && channels_.reserved(path))
    return 0; // IO-9b: it has ended (a rehomed message, uncapped, is still to be read)
  // The processes waiting on `path`, from the receiver index (no scan).
  std::vector<process *> list;
  list.swap(woken_);
  procs_.take_receivers(path, list);
  for (process *proc : list) {
    proc->recv_path.reset();
    proc->recv_deadline.reset();
    proc->state.result = msg;
    // A call parked in the await_call phase takes the message; otherwise patch the nil
    // placeholder that msg-recv left in the parent frame.
    if (!deliver_await(proc->state, msg) && !proc->state.stack.empty() &&
        !proc->state.stack.back().results.empty())
      proc->state.stack.back().results.back() = msg;
    procs_.set_status(*proc, process_status::ready);
    // One subscribed at another home before this key's home changed: its wait there is over.
    if (!remote_waits_.empty())
      end_remote_wait(proc->pid);
  }
  const int woken = static_cast<int>(list.size());
  list.clear();
  woken_.swap(list);
  // The hosts waiting on it (IO-9b), each given this one.
  const std::size_t hosts = flow ? detail::channel_table::give(*flow, &msg, nullptr) : 0;
  // The remote waiters this home recorded (S2b.4), each by a deliver to its group.
  const std::size_t remote =
      remote_waiters_.empty() ? 0 : deliver_remote(path, msg, woken > 0 || hosts > 0);
  // If no process was waiting, queue for later msg-recv calls. A message past the cap is dropped,
  // and counted; an uncapped one (rehomed: its old home had accepted it) goes past the cap. A key
  // with a policy has its own cap (a program's send to it was refused or parked before this, so
  // what is dropped here is a host's post, another group's send, or a `drop` policy's).
  if (woken == 0 && remote == 0 && hosts == 0) {
    auto &q = pending_messages_[path];
    const std::size_t bytes = flow ? detail::message_bytes(msg) : 0;
    const bool fits =
        flow && flow->policy
            ? uncapped || detail::channel_table::fits(*flow, q.size(), bytes)
            : uncapped || max_pending_messages == 0 || q.size() < max_pending_messages;
    if (fits) {
      q.push_back(msg);
      if (flow) {
        flow->bytes += bytes;
        ++flow->sent;
        if (tee && flow->policy && !flow->policy->copies.empty())
          tee_out(*flow->policy, msg); // IO-1b: what it took, copied
      }
      if (routing_on())
        pending_changed_.note(path, q.size()); // for the next publish (MS-11)
    } else {
      if (flow)
        ++flow->dropped;
      ingress_counts_.pending_dropped.fetch_add(1, std::memory_order_relaxed);
    }
  } else if (flow) {
    ++flow->sent;
    if (tee && flow->policy && !flow->policy->copies.empty())
      tee_out(*flow->policy, msg); // IO-1b: what it took, copied
  }
  if (hosts > 0)
    channels_.drop_bare(path); // an undeclared key keeps no state for a host that has its message
  return woken + static_cast<int>(remote + hosts);
}

bool async_scheduler::deliver_to(int pid, std::uint64_t seq, const std::string &key,
                                 const value_t &msg) {
  // Only the wait it was meant for (td 4.6): the same process, still waiting on `key` with that
  // recv_seq; else stale.
  process *const p = procs_.find(pid);
  if (!p || p->status != process_status::waiting || !p->recv_path || p->recv_seq != seq ||
      *p->recv_path != key)
    return false;
  // The frame first, then the wait (S2b.R2, C-m3): a throw while patching leaves the wait whole,
  // for the throw rule's resubscribe.
  p->state.result = msg;
  if (!deliver_await(p->state, msg) && !p->state.stack.empty() &&
      !p->state.stack.back().results.empty())
    p->state.stack.back().results.back() = msg;
  deliver_patched_ = true; // the throw rule: from here on it is delivered
  p->recv_path.reset();
  p->recv_deadline.reset();
  procs_.set_status(*p, process_status::ready);
  if (!remote_waits_.empty()) {
    const auto w = remote_waits_.find(pid);
    if (w != remote_waits_.end() && w->second.seq == seq)
      forget_remote_wait(w); // answered: its home used the record
  }
  return true;
}

bool async_scheduler::raise_to(int pid, std::uint64_t seq, const std::string &key,
                               const value_t &error) {
  process *const p = procs_.find(pid);
  if (!p || p->status != process_status::waiting || !p->recv_path || p->recv_seq != seq ||
      *p->recv_path != key)
    return false;
  raise_at_park(p->state, error);
  deliver_patched_ = true;
  p->recv_path.reset();
  p->recv_deadline.reset();
  procs_.set_status(*p, process_status::ready);
  if (!remote_waits_.empty()) {
    const auto w = remote_waits_.find(pid);
    if (w != remote_waits_.end() && w->second.seq == seq)
      forget_remote_wait(w); // answered: its home used the record
  }
  return true;
}

std::optional<value_t> async_scheduler::pop_pending_message(const std::string &path) {
  if (homed_elsewhere(path, nullptr))
    return std::nullopt; // its FIFO is at its home: a receive subscribes there (S2b.4)
  auto it = pending_messages_.find(path);
  if (it == pending_messages_.end() || it->second.empty())
    return std::nullopt;
  auto msg = std::move(it->second.front());
  it->second.pop_front();
  if (routing_on())
    pending_changed_.note(path, it->second.size()); // MS-11
  if (it->second.empty())
    pending_messages_.erase(it);
  if (!channels_.empty())
    channel_popped(path, detail::message_bytes(msg)); // IO-1: room for a parked sender
  return msg;
}

std::size_t async_scheduler::pending_message_count(const std::string &path) const {
  // A key homed in another group: the count its home last published, at most a pump stale
  // (MS-11, S2c-report D4); 0 once that home is closed. The home is the cache's, as every message
  // operation's here.
  if (group_ref home; homed_elsewhere(path, &home)) {
    std::size_t n = 0;
    home.visit([&](async_scheduler &s) { n = s.published_pending(path); });
    return n;
  }
  auto it = pending_messages_.find(path);
  if (it == pending_messages_.end())
    return 0;
  return it->second.size();
}

std::size_t async_scheduler::published_pending(const std::string &key) const {
  std::lock_guard<std::mutex> lock(pub_mu_);
  const auto it = pub_pending_.find(key);
  return it == pub_pending_.end() ? 0 : it->second;
}

bool async_scheduler::has_published_pending() const {
  std::lock_guard<std::mutex> lock(pub_mu_);
  return !pub_pending_.empty();
}

void async_scheduler::publish_pending() {
  // publish_info's (a router set), at the run loop's end. Off, nothing reads the counts (no group
  // has a key homed elsewhere: RT-1) and nothing is recorded: what was published goes.
  pending_record &r = pending_changed_;
  if (!routing_on()) {
    if (!r.keys.empty())
      r.keys.clear();
    if (r.on) {
      try {
        std::unordered_map<std::string, std::size_t> old; // MSVC's empty map allocates
        {
          std::lock_guard<std::mutex> lock(pub_mu_);
          old.swap(pub_pending_); // freed outside the lock
        }
      } catch (...) {
        // No memory for it (it must not throw out of publish_info; R2a N-3): freed under the lock.
        std::lock_guard<std::mutex> lock(pub_mu_);
        pub_pending_.clear();
      }
      r.on = false;
    }
    return;
  }
  const std::uint64_t epoch = router_->epoch();
  try {
    if (!r.on || r.all || epoch != r.epoch) {
      // Every key: their FIFOs may have changed unrecorded since the last publish. The router is
      // off only while no group but group 0 registered (no reader), and that ends with an epoch
      // move; the registration that turns it on posts group 0 a no-op so that group 0, which
      // may have nothing else to run, publishes at its next run loop (register_prefix; R2b SF-2).
      std::unordered_map<std::string, std::size_t> counts;
      for (const auto &[key, q] : pending_messages_)
        if (!q.empty() && key.find('#') == std::string::npos)
          counts.emplace(key, q.size());
      std::lock_guard<std::mutex> lock(pub_mu_);
      pub_pending_.swap(counts); // the old counts are freed after the lock, as counts goes
    } else if (!r.keys.empty()) {
      // The changed keys, a zero erasing; a new key's node moves over (no allocation under the
      // lock but a rehash).
      std::lock_guard<std::mutex> lock(pub_mu_);
      for (auto it = r.keys.begin(); it != r.keys.end();) {
        const auto at = it++;
        if (at->second == 0)
          pub_pending_.erase(at->first);
        else if (const auto p = pub_pending_.find(at->first); p != pub_pending_.end())
          p->second = at->second;
        else
          pub_pending_.insert(r.keys.extract(at));
      }
    }
    if (!r.keys.empty())
      r.keys.clear();
    r.on = true;
    r.all = false;
    r.epoch = epoch;
  } catch (...) {
    // No memory (it must not throw out of publish_info): the next publish takes every key.
    r.keys.clear();
    r.on = true; // what was published (partly updated) goes once the router is off
    r.all = true;
  }
}

std::size_t async_scheduler::total_pending_messages() const {
  std::size_t total = 0;
  for (const auto &[_, q] : pending_messages_)
    total += q.size();
  return total;
}

// ---------------------------------------------------------------------------
// Channel flow (IO-1: channel_flow.h; docs/roadmap/ARIADNE_STDIO.md 5.3)
// ---------------------------------------------------------------------------

bool async_scheduler::parked_sender(const process &p, const std::string &key) const {
  const std::string *on = channels_.parked_on(p.pid);
  return on && *on == key && p.status == process_status::waiting && p.recv_path &&
         *p.recv_path == detail::send_wait_key(key);
}

void async_scheduler::wake_with(process &p, const value_t &v) {
  p.recv_path.reset();
  p.recv_deadline.reset();
  p.state.result = v;
  // An await_call frame (a parked sender's msg-send) takes it; else msg-recv's placeholder.
  if (!deliver_await(p.state, v) && !p.state.stack.empty() && !p.state.stack.back().results.empty())
    p.state.stack.back().results.back() = v;
  procs_.set_status(p, process_status::ready); // out of the receiver index
  if (!remote_waits_.empty())
    end_remote_wait(p.pid);
}

void async_scheduler::prune_senders(detail::channel_table::entry &e, const std::string &key) {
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

void async_scheduler::channel_popped(const std::string &key, std::size_t bytes) {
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
    // Published on the state bus now that it is admitted, not when it parked; then queued (or
    // taken by a receiver waiting, though none waits while senders are parked), counted and
    // copied, as a send that found room; then its msg-send returns.
    if (next.admit)
      next.admit(next.msg, next.reply);
    deliver_home(key, next.msg, /*uncapped=*/true, /*tee=*/!next.copy);
    if (process *p = procs_.find(next.pid)) // a symbol reply (print's, IO-2) gives nil
      wake_with(*p, std::holds_alternative<symbol>(next.reply.v) ? value_t() : next.reply);
    if (next.done)
      next.done(true);       // a host's (IO-9b)
    e = channels_.find(key); // deliver_home made no entry, but stays safe if one went
    if (!e)
      return;
  }
}

bool async_scheduler::declare_channel(const std::string &key, const channel_flow_policy &policy) {
  if (homed_elsewhere(key, nullptr))
    return false; // declared at its home, by a program that runs there
  if (!policy.copies.empty() && !detail::copies_refusal(key, policy.copies).empty())
    return false; // IO-1b: more than 8 copies, itself, a '#' key, or one twice
  detail::channel_table::entry *e = channels_.find(key);
  if (e && e->policy)
    return *e->policy == policy;
  if (!e)
    e = &flow_entry(key);
  e->policy = policy; // new, or closed (or copied into) before it was declared
  // IO-1b: each copy homed here paces this key's senders: a pop or a close there admits them. A
  // copy homed elsewhere is recorded too (copy_room gives it room meanwhile), so the entry made
  // when its key comes here, as a document placed back in this group, paces this key at once.
  for (const std::string &c : policy.copies) {
    channels_.note_copier(c, key);
    if (!homed_elsewhere(c, nullptr)) {
      std::vector<std::string> &pacing = flow_entry(c).pacing;
      if (std::find(pacing.begin(), pacing.end(), key) == pacing.end())
        pacing.push_back(key);
    }
  }
  return true;
}

send_gate async_scheduler::check_send(const std::string &key, std::size_t bytes) {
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

send_gate async_scheduler::check_policy_send(detail::channel_table::entry &e,
                                             const std::string &key, std::size_t bytes) {
  if (taker_waits(key))
    return send_gate::open; // a receiver takes it, here or in another group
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
    return send_gate::open; // deliver_home drops it, and counts it
  case channel_full::refuse:
    ++e.refused;
    return send_gate::full;
  case channel_full::wait:
    return send_gate::park;
  }
  return send_gate::open;
}

bool async_scheduler::park_sender(int pid, const std::string &key, value_t msg, value_t reply,
                                  std::optional<double> seconds, send_admit_fn admit) {
  const std::string wait = detail::send_wait_key(key);
  // The wait key has a '#': never routed, so the wait is here.
  const bool parked =
      seconds ? receive_message_until(pid, wait, *seconds) : receive_message(pid, wait);
  if (!parked)
    return false;
  const std::size_t bytes = detail::message_bytes(msg);
  channels_.park(key, {pid, std::move(msg), std::move(reply), bytes, std::move(admit)});
  ++channels_.get(key).waited;
  return true;
}

int async_scheduler::close_channel(const std::string &key, const std::string &code,
                                   const std::string &reason) {
  if (homed_elsewhere(key, nullptr))
    return -1;
  detail::channel_table::entry *found = channels_.find(key);
  if (found ? found->closed : channels_.reserved(key))
    return 0;
  if (!found)
    found = &flow_entry(key);
  found->closed = true;
  found->end = {code, reason};
  // Every receiver parked on it (none waits while messages are queued): nil after done, else a
  // raise at its receive; here, and in the groups whose receivers subscribed here. Each raise
  // gets its own error: a raise writes its traceback and cause into the one it throws.
  std::vector<process *> list;
  procs_.take_receivers(key, list);
  for (process *p : list) {
    if (found->end.code == "done")
      wake_with(*p, value_t());
    else
      raise_with(*p, end_answer(found->end));
  }
  detail::channel_table::give(*found, nullptr, &found->end); // the hosts waiting on it
  if (!remote_waiters_.empty() && pending_message_count(key) == 0)
    end_remote_waiters(key, end_answer(found->end));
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

std::size_t async_scheduler::release_channels(const std::string &prefix) {
  if (channels_.empty())
    return 0;
  const std::size_t kept = channels_.reservations().size();
  auto taken = channels_.take_under(prefix);
  if (channels_.reservations().size() != kept)
    publish_reserved();
  for (auto &[key, e] : taken) {
    const channel_end released = detail::released_end();
    detail::channel_table::give(e, nullptr, &released);
    wake_senders_closed(e.senders, key, released);
  }
  if (!taken.empty())
    admit_all_tees(); // IO-1b: a released copy paces no more
  return taken.size();
}

bool async_scheduler::release_channel(const std::string &key) {
  if (homed_elsewhere(key, nullptr))
    return false;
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
  if (pending_messages_.erase(key) > 0 && routing_on())
    pending_changed_.note(key, 0); // for the next publish (MS-11)
  if (paced)
    admit_all_tees(); // IO-1b: a released copy paces no more
  return true;
}

int async_scheduler::deliver_past_capacity(const std::string &key, const value_t &msg) {
  check_not_in_kernel("async_scheduler::deliver_past_capacity");
  if (routing_on() && homed_elsewhere(key, nullptr))
    return deliver_to_receivers(key, msg); // its home's rule
  const detail::channel_table::entry *e = channels_.empty() ? nullptr : channels_.find(key);
  if (!e || !e->policy || e->closed)
    return deliver_home(key, msg, false, /*tee=*/true);
  // Queued whatever the room (IO-Q3 (a)), and copied as what it took (IO-1b).
  return deliver_home(key, msg, /*uncapped=*/true, /*tee=*/true);
}

// ---------------------------------------------------------------------------
// Tee (IO-1b: channel_flow.h; docs/roadmap/ARIADNE_STDIO.md 5.5.1)
// ---------------------------------------------------------------------------

detail::channel_table::entry &async_scheduler::flow_entry(const std::string &key) {
  if (detail::channel_table::entry *e = channels_.find(key))
    return *e;
  detail::channel_table::entry &e = channels_.get(key);
  if (const auto q = pending_messages_.find(key); q != pending_messages_.end())
    for (const value_t &m : q->second)
      e.bytes += detail::message_bytes(m);
  // The keys declared to copy into it already (its state was released, and is made again):
  // the table keeps them, so a new entry costs no walk over the others.
  if (const std::vector<std::string> *by = channels_.copiers_of(key))
    e.pacing = *by;
  return e;
}

bool async_scheduler::taker_waits(const std::string &key) const {
  if (procs_.receivers_on(key) > 0)
    return true;
  if (!channels_.empty())
    if (const detail::channel_table::entry *e = channels_.find(key); e && !e->takers.empty())
      return true; // a host's (IO-9b)
  if (!remote_waiters_.empty())
    if (const auto r = remote_waiters_.find(key); r != remote_waiters_.end() && !r->second.empty())
      return true;
  return false;
}

bool async_scheduler::copy_room(const std::string &key, std::size_t bytes) const {
  // No credit crosses groups: a copy homed elsewhere never paces (its home drops it when full).
  if (homed_elsewhere(key, nullptr))
    return true;
  const detail::channel_table::entry *e = channels_.find(key);
  if (!e || e->closed || !e->policy || e->policy->full != channel_full::wait)
    return true; // undeclared, closed, drop or refuse: a full one drops the copy, and counts it
  if (taker_waits(key))
    return true;
  const auto q = pending_messages_.find(key);
  return detail::channel_table::fits(*e, q == pending_messages_.end() ? 0 : q->second.size(),
                                     bytes);
}

void async_scheduler::tee_out(const channel_flow_policy &policy, const value_t &msg) {
  // One hop: each copy is delivered without its own target's copies, in an envelope of its own.
  for (const std::string &c : policy.copies) {
    if (group_ref home; homed_elsewhere(c, &home)) {
      detail::route_entry e;
      e.what = detail::route_entry::kind::send;
      e.key = c;
      e.value = detail::copy_envelope(msg);
      e.copy = true;
      post_routed(std::move(home), std::move(e)); // refused at its home's cap: ingress_refused
      continue;
    }
    deliver_home(c, detail::copy_envelope(msg), /*uncapped=*/false, /*tee=*/false);
  }
}

send_gate async_scheduler::check_tee_send(detail::channel_table::entry &e, const std::string &key,
                                          std::size_t bytes) {
  // The primary answers first, as one with no copies does: full, a `drop` primary drops it (and
  // makes no copies), a `refuse` one refuses it, a `wait` one parks the sender.
  if (!e.senders.empty())
    prune_senders(e, key);
  const auto q = pending_messages_.find(key);
  const std::size_t count = q == pending_messages_.end() ? 0 : q->second.size();
  if (!taker_waits(key) && !detail::channel_table::fits(e, count, bytes)) {
    switch (e.policy->full) {
    case channel_full::drop:
      return send_gate::open; // deliver_home drops it, and counts it
    case channel_full::refuse:
      ++e.refused;
      return send_gate::full;
    case channel_full::wait:
      return send_gate::park;
    }
  }
  // The primary would take it: behind the senders parked before it, and once every `wait` copy
  // has room, all at once.
  if (!e.senders.empty())
    return send_gate::park;
  for (const std::string &c : e.policy->copies)
    if (!copy_room(c, bytes))
      return send_gate::park;
  return send_gate::open;
}

bool async_scheduler::admit_head(const std::string &key) {
  detail::channel_table::entry *e = channels_.find(key);
  if (!e || e->closed)
    return false;
  while (!e->senders.empty()) { // its oldest sender still parked (not timed out, killed, ...)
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
  const auto q = pending_messages_.find(key);
  const std::size_t count = q == pending_messages_.end() ? 0 : q->second.size();
  const bool room = taker_waits(key) || detail::channel_table::fits(*e, count, bytes);
  if (!room && (!e->policy || e->policy->full == channel_full::wait))
    return false;
  detail::channel_table::parked next = std::move(e->senders.front());
  e->senders.pop_front();
  channels_.forget(next.pid);
  process *const p = procs_.find(next.pid);
  if (room) {
    // On the state bus now that it is admitted (IO-1's D5); then queued (or taken by a receiver
    // waiting), counted and copied, as a send that found room.
    if (next.admit)
      next.admit(next.msg, next.reply);
    deliver_home(key, next.msg, /*uncapped=*/true, /*tee=*/!next.copy);
    if (p) // a symbol reply (print's, IO-2) gives nil
      wake_with(*p, std::holds_alternative<symbol>(next.reply.v) ? value_t() : next.reply);
    if (next.done)
      next.done(true);
    return true;
  }
  // A `drop` or `refuse` primary that filled while its sender waited for a copy's room (a host's
  // post): settled as a send now would be, with no copies. A dropped one was sent, as a send to a
  // full `drop` channel is (on the state bus, {status path}); a refused one was not.
  if (e->policy->full == channel_full::drop) {
    if (next.admit)
      next.admit(next.msg, next.reply);
    ++e->dropped;
    ingress_counts_.pending_dropped.fetch_add(1, std::memory_order_relaxed);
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

void async_scheduler::admit_tee(const std::string &key) {
  const detail::channel_table::entry *e = channels_.find(key);
  if (!e)
    return;
  // The senders parked on `key` and on the keys that copy into it: the one that parked first gets
  // the room first. After each one settled, again from the oldest.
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

void async_scheduler::admit_all_tees() {
  std::vector<std::string> keys;
  for (const auto &[k, e] : channels_.all())
    if (!e.senders.empty() && e.policy && !e.policy->copies.empty())
      keys.push_back(k);
  for (const std::string &k : keys)
    while (admit_head(k)) {
    }
}

value_t async_scheduler::end_answer(const channel_end &end) {
  return end.code == "done" ? value_t() : channel_closed_error("msg-recv", end);
}

void async_scheduler::raise_with(process &p, const value_t &error) {
  p.recv_path.reset();
  p.recv_deadline.reset();
  raise_at_park(p.state, error);
  procs_.set_status(p, process_status::ready);
  if (!remote_waits_.empty())
    end_remote_wait(p.pid);
}

void async_scheduler::wake_senders_closed(std::deque<detail::channel_table::parked> &senders,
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
      raise_with(*p, channel_closed_error(verb->name.c_str(), end));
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

host_send_result async_scheduler::host_send(const std::string &key, value_t msg,
                                            host_sent_fn done) {
  return send_for_host(key, std::move(msg), std::move(done), /*copy=*/false);
}

host_send_result async_scheduler::host_send_copy(const std::string &key, value_t msg,
                                                 host_sent_fn done) {
  return send_for_host(key, std::move(msg), std::move(done), /*copy=*/true);
}

host_send_result async_scheduler::send_for_host(const std::string &key, value_t msg,
                                                host_sent_fn done, bool copy) {
  check_not_in_kernel("async_scheduler::host_send");
  verify_pump_owner(*this, "async_scheduler::host_send");
  using kind = host_send_result::kind;
  if (group_ref home; homed_elsewhere(key, &home)) {
    if (!copy)
      return {kind::remote, 0}; // no answer comes back from another group's home
    detail::route_entry e;      // as tee_out sends one
    e.what = detail::route_entry::kind::send;
    e.key = key;
    e.value = std::move(msg);
    e.copy = true;
    post_routed(std::move(home), std::move(e));
    return {kind::taken, 0};
  }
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
  deliver_home(key, msg, /*uncapped=*/false, /*tee=*/!copy);
  return {kind::taken, 0};
}

bool async_scheduler::cancel_host_send(const std::string &key, std::uint64_t ticket) {
  verify_pump_owner(*this, "async_scheduler::cancel_host_send");
  if (!channels_.cancel_host(key, ticket))
    return false;
  // A sender behind it may fit where it did not.
  channel_popped(key, 0);
  return true;
}

bool async_scheduler::admit_host_send(const std::string &key, std::uint64_t ticket) {
  check_not_in_kernel("async_scheduler::admit_host_send");
  verify_pump_owner(*this, "async_scheduler::admit_host_send");
  const std::optional<detail::channel_table::parked> next = channels_.take_host(key, ticket);
  if (!next)
    return false;
  deliver_home(key, next->msg, /*uncapped=*/true, /*tee=*/!next->copy);
  if (next->done)
    next->done(true);
  return true;
}

host_receive_result async_scheduler::host_receive(const std::string &key, host_take_fn take) {
  check_not_in_kernel("async_scheduler::host_receive");
  verify_pump_owner(*this, "async_scheduler::host_receive");
  using kind = host_receive_result::kind;
  host_receive_result r;
  if (homed_elsewhere(key, nullptr))
    return r; // remote: a home answers processes only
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

bool async_scheduler::cancel_host_receive(const std::string &key, std::uint64_t ticket) {
  verify_pump_owner(*this, "async_scheduler::cancel_host_receive");
  return channels_.cancel_taker(key, ticket);
}

bool async_scheduler::post_call(std::function<void(scheduler_base &)> fn) {
  control_cmd cmd;
  cmd.what = control_cmd::kind::query;
  cmd.query = std::move(fn);
  return post_control(-1, std::move(cmd)); // a query names no process
}

const channel_end *async_scheduler::channel_closed(const std::string &key) const {
  return channels_.empty() ? nullptr : channels_.end_of(key);
}

bool async_scheduler::channel_declared(const std::string &key) const {
  if (channels_.empty())
    return false;
  const detail::channel_table::entry *e = channels_.find(key);
  return e && e->policy.has_value();
}

channel_stats async_scheduler::get_channel_stats(const std::string &key) const {
  channel_stats s;
  s.policy.capacity = max_pending_messages;
  if (homed_elsewhere(key, nullptr)) {
    s.remote = true;
    s.queued = pending_message_count(key);
    return s;
  }
  const auto q = pending_messages_.find(key);
  s.queued = q == pending_messages_.end() ? 0 : q->second.size();
  s.receivers = procs_.receivers_on(key);
  if (!remote_waiters_.empty())
    if (const auto r = remote_waiters_.find(key); r != remote_waiters_.end())
      s.receivers += r->second.size();
  const detail::channel_table::entry *e = channels_.empty() ? nullptr : channels_.find(key);
  if (!e) {
    if (q != pending_messages_.end())
      for (const value_t &m : q->second)
        s.bytes += detail::message_bytes(m);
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

bool async_scheduler::drop_forged(const std::string &key) {
  if (!channel_host_sends(key))
    return false;
  ++channels_.get(key).dropped;
  ingress_counts_.pending_dropped.fetch_add(1, std::memory_order_relaxed);
  return true;
}

bool async_scheduler::reserve_channels(const std::string &prefix) {
  verify_pump_owner(*this, "async_scheduler::reserve_channels");
  if (homed_elsewhere(prefix, nullptr))
    return false;
  if (channels_.reserve(prefix))
    publish_reserved();
  return true;
}

bool async_scheduler::channel_reserved(const std::string &key) const {
  // A key homed in another group is its home's to answer for, as it last said (published_reserved).
  if (group_ref home; homed_elsewhere(key, &home)) {
    bool kept = false;
    home.visit([&](async_scheduler &s) { kept = s.published_reserved(key); });
    return kept;
  }
  return !channels_.empty() && channels_.reserved(key);
}

void async_scheduler::publish_reserved() {
  std::vector<std::string> now = channels_.reservations();
  std::lock_guard<std::mutex> lock(pub_mu_);
  pub_reserved_.swap(now);
}

bool async_scheduler::published_reserved(const std::string &key) const {
  std::lock_guard<std::mutex> lock(pub_mu_);
  return detail::channel_table::reserved_by(pub_reserved_, key);
}

bool async_scheduler::channel_host_sends(const std::string &key) const {
  return !channels_.empty() && channels_.host_sends(key);
}

bool async_scheduler::hold_handle(host_handle h) {
  verify_pump_owner(*this, "async_scheduler::hold_handle");
  if (!handles_.hold(std::move(h)))
    return false;
  pub_generation_ = ~std::uint64_t{0}; // the row that lists it is published afresh
  return true;
}

bool async_scheduler::drop_handle(const std::string &name) {
  verify_pump_owner(*this, "async_scheduler::drop_handle");
  if (!handles_.drop(name))
    return false;
  pub_generation_ = ~std::uint64_t{0};
  return true;
}

bool async_scheduler::post_message(const std::string &path, const value_t &msg) {
  // Callable from any thread — the ONLY thread-safe entry point into messaging. Just enqueue
  // under the lock; delivery happens on the scheduler thread in drain_ingress(). A driver
  // blocked in wait_for_work() wakes.
  // S2b.4: a key the router homes in another group goes there as a send, the home's cap applying
  // (exec_router.h, "Host posts"). The router's lookup is thread-safe; the cache is not, and is
  // not used here.
  const bool hashed = path.find('#') != std::string::npos;
  const auto as_send = [&] {
    detail::route_entry e;
    e.what = detail::route_entry::kind::send;
    e.key = path;
    e.value = msg;
    return e;
  };
  if (router_ && !hashed && router_->active()) {
    // An island (no prefix of its own) keeps the keys no other group's prefix covers (S2b.0a): it
    // asks only for a covering prefix, never building group 0.
    const bool island = !router_->has_prefix(route_self_);
    group_ref home = island ? router_->prefix_home_of(path) : router_->home_of(path);
    if (home && home != route_self_)
      return post_routed(std::move(home), as_send()) > 0;
  }
  // A '#' key's post is a runtime reply (a kernel's, a task's, a lane's): a completion, never
  // capped (S2b.R2, S-M1); its waiter would wait for good.
  const int pushed =
      push_capped(ingress_entry(std::in_place_type<posted_message>, path, msg), !hashed);
  if (pushed > 0)
    return true;
  if (pushed != -2)
    return false; // at its cap, or its destructor took the queue
  // Its teardown routes its messages out (leave_router; S2b.R3, K-3): a key it homed goes through
  // its own handle as a send (its queue, its late queue, or on by the forwarding address), after
  // what the teardown sends on. A message that would have died with it in its queue (a '#' key's,
  // an island's own) dies now, counted, as it would have there.
  if (hashed || !route_self_ || !prefixed_once_.load(std::memory_order_relaxed)) {
    ingress_counts_.destroy_dropped.fetch_add(1, std::memory_order_relaxed);
    return true;
  }
  return post_routed(route_self_, as_send()) > 0;
}

int async_scheduler::push_capped(ingress_entry &&e, bool capped) {
  // The wait is notified under the lock: once the poster lets go of it, it touches the scheduler
  // no more, so a scheduler thread that drains this post may destroy the scheduler.
  std::lock_guard<std::mutex> lock(ingress_mutex_);
  // 1: pushed; 0: refused at the cap (counted); -1: the destructor took the queue; -2: a message,
  // which the teardown routes out (post_message sends it through the handle).
  if (destroying_)
    return -1; // the destructor took the queue: nothing posted now would be applied
  if (routed_out_ && std::holds_alternative<posted_message>(e))
    return -2;
  // The cap (S2-Q10) counts the capped entries in the queue; a drain empties it.
  if (capped) {
    const std::size_t cap = ingress_cap_.load(std::memory_order_relaxed);
    if (cap != 0 && ingress_capped_ >= cap) {
      ingress_counts_.ingress_refused.fetch_add(1, std::memory_order_relaxed);
      return 0;
    }
    ++ingress_capped_;
  }
  // The posts are serialized by the lock: a plain load and store, no locked read-modify-write.
  if (std::holds_alternative<posted_message>(e))
    ingress_posts_.store(ingress_posts_.load(std::memory_order_relaxed) + 1,
                         std::memory_order_relaxed);
  ingress_.push_back(std::move(e));
  ingress_pending_.store(true, std::memory_order_seq_cst);
  notify_work();
  return 1;
}

// --- Stage 2: the router (S2b; exec_router.h). The protocol's ends are in exec_router.cpp. ---

void async_scheduler::set_router(exec_router *router, group_ref self) {
  router_ = router;
  route_self_ = std::move(self);
  // exec_group registers its prefixes before this (S2b.R2, C-M4): a group that had one forwards
  // what it holds at its teardown even once unregistered.
  if (router_ && route_self_ && router_->has_prefix(route_self_))
    prefixed_once_.store(true, std::memory_order_relaxed);
}

bool async_scheduler::post_route(detail::route_entry e) {
  // Only a send counts against the cap, unless it is a rehomed one (S2-Q10).
  const bool capped = e.what == detail::route_entry::kind::send && !e.uncapped;
  return push_capped(ingress_entry(std::in_place_type<detail::route_entry>, std::move(e)), capped) >
         0;
}

void async_scheduler::set_ingress_cap(std::size_t cap) {
  std::lock_guard<std::mutex> lock(ingress_mutex_); // a post reads it under the lock
  ingress_cap_.store(cap, std::memory_order_relaxed);
  ingress_cap_set_ = true;
}

async_scheduler::ingress_stats async_scheduler::ingress_counters() const noexcept {
  const auto get = [](const std::atomic<std::uint64_t> &a) {
    return a.load(std::memory_order_relaxed);
  };
  const ingress_counter_set &c = ingress_counts_;
  ingress_stats s;
  s.ingress_refused = get(c.ingress_refused);
  s.requeued = get(c.requeued);
  s.stale_dropped = get(c.stale_dropped);
  s.pending_dropped = get(c.pending_dropped);
  s.control_refused = get(c.control_refused);
  s.throw_dropped = get(c.throw_dropped);
  s.destroy_dropped = get(c.destroy_dropped);
  s.priority_refused = get(c.priority_refused);
  return s;
}

void async_scheduler::drain_ingress() {
  check_not_in_kernel("async_scheduler::drain_ingress");
  // What a step does first: deliver the posts, finish the settled calls, charge the ones still
  // running, and wake the sleepers and timed waits that are due ((await f seconds)), so a driver
  // that only drains while nothing is runnable still sees them.
  chain_valid_ = false;
  drain(false);
}

// ---------------------------------------------------------------------------
// Async calls (docs/STATE_EXEC_EXCEPTIONS.md 3)
// ---------------------------------------------------------------------------

void async_scheduler::track_async_call(std::shared_ptr<async_call> call) {
  call->owner_serial_ = serial(); // what the foreign-future check compares (S1-Q2)
  async_calls_.push_back(std::move(call));
}

void async_scheduler::post_async_completion(std::shared_ptr<async_call> call) {
  std::lock_guard<std::mutex> lock(ingress_mutex_); // notified under it: see post_message
  ingress_posts_.store(ingress_posts_.load(std::memory_order_relaxed) + 1,
                       std::memory_order_relaxed); // serialized by the lock, as in post_message
  completions_.push_back(std::move(call));
  ingress_pending_.store(true, std::memory_order_seq_cst);
  notify_work();
}

void async_scheduler::wake_async_waiters(const std::string &channel) {
  std::vector<process *> list;
  list.swap(woken_);
  procs_.take_receivers(channel, list);
  for (process *proc : list) {
    proc->recv_path.reset();
    proc->recv_deadline.reset();
    deliver_await(proc->state, nil_value()); // the frame reads the call's outcome
    procs_.set_status(*proc, process_status::ready);
  }
  list.clear();
  woken_.swap(list);
}

void async_scheduler::finish_async_call(const std::shared_ptr<async_call> &call) {
  // Finished once (td 4.9, S0.9): the first finish or cancel claims the call, and a later one (its
  // completion after a cancel or a timeout, or after an outcome() that finished it first) charges
  // nothing more. The processes waiting on its channel are woken either way: one that awaited
  // the call since (a fork child, once its parent was killed) would otherwise wait for good.
  if (call->closed_.exchange(true, std::memory_order_acq_rel)) {
    wake_async_waiters(call->channel());
    return;
  }
  const auto it = std::find(async_calls_.begin(), async_calls_.end(), call);
  if (it == async_calls_.end()) {
    wake_async_waiters(call->channel()); // not tracked here: nothing to charge
    return;
  }
  async_calls_.erase(it);
  // Claimed and off the list: nothing finishes it again, so its waiters are woken even when what
  // follows throws (the rate's publication runs the tree's slots; a kill at a limit can throw).
  try {
    process *proc = procs_.find(call->pid());
    double rate = 0.0;
    if (proc && !is_finished(proc->status)) {
      // Read before charging: publishing the rate writes the tree, whose slots may kill or reap.
      rate = async_steps_per_cpu_ms(*proc);
      proc = procs_.find(call->pid());
    }
    if (proc && !is_finished(proc->status)) {
      // The rest of the call is charged before its process resumes (3.8): a call that used up
      // the budget kills the process instead.
      const clock::time_point now = clock::now();
      detail::charge_async_call(*proc, *call, rate, true, now);
      if (proc->max_memory > 0)
        proc->heap_alloc_bytes += call->alloc_bytes();
      check_limits(*proc, now);
    } else {
      call->charged.closed = true;
    }
  } catch (...) {
    wake_async_waiters(call->channel());
    throw;
  }
  wake_async_waiters(call->channel());
}

void async_scheduler::charge_async_calls(clock::time_point now) {
  // Every started call is charged its run and CPU time so far (3.8), then the processes it
  // charged are checked against their limits, all at the one reading `now` (they are waiting:
  // their elapsed time doesn't depend on it). The tree's rate is read once, before the walk:
  // reading it may publish it, a write to the tree whose slots may kill or reap, and none may
  // run while the list is walked. So the walk is in place: only a call's own timeout changes
  // the list then (its settling may kill), and from the first one on, the rest goes over a copy.
  const std::optional<double> tree = tree_rate_for_calls();
  charged_.clear();
  for (std::size_t i = 0; i < async_calls_.size(); ++i) {
    async_call &call = *async_calls_[i];
    const int pid = call.pid();
    process *proc = procs_.find(pid);
    if (!proc || is_finished(proc->status))
      continue;
    if (!call.finished() && call.past_timeout(now)) {
      charge_async_calls_from(i, now, tree);
      return;
    }
    const std::optional<double> rate = walk_rate(*proc, call, tree);
    if (!rate)
      continue;
    detail::charge_async_call(*proc, call, *rate, false, now);
    if (std::find(charged_.begin(), charged_.end(), pid) == charged_.end())
      charged_.push_back(pid);
  }
  check_charged(now);
}

void async_scheduler::charge_async_calls_from(std::size_t first, clock::time_point now,
                                              std::optional<double> tree) {
  // A copy: a timeout settles its call, whose final charge may kill its process, and settling
  // or killing may publish the rate, a write to the tree whose slots may change the list or
  // reap. Processes are found again by pid after anything that may have reaped one.
  const std::vector<std::shared_ptr<async_call>> calls(
      async_calls_.begin() + static_cast<std::ptrdiff_t>(first), async_calls_.end());
  for (const std::shared_ptr<async_call> &call : calls) {
    const int pid = call->pid();
    process *proc = procs_.find(pid);
    if (!proc || is_finished(proc->status))
      continue;
    if (!call->finished() && call->past_timeout(now) && call->settle_timeout()) {
      // Its own timeout: it raises TimeoutError at the call, and its kernel is told to stop. It
      // is finished, and its waiters woken, even when its cancel hook throws (against its
      // contract), which is reported after.
      try {
        call->cancel();
      } catch (...) {
        finish_async_call(call);
        throw;
      }
      finish_async_call(call);
      continue;
    }
    const std::optional<double> rate = walk_rate(*proc, *call, tree);
    if (!rate)
      continue;
    detail::charge_async_call(*proc, *call, *rate, false, now);
    if (std::find(charged_.begin(), charged_.end(), pid) == charged_.end())
      charged_.push_back(pid);
  }
  check_charged(now);
}

std::optional<double> async_scheduler::tree_rate_for_calls() {
  // The rate the calls without one of their own are charged at, when a started call of a live
  // process needs it: read (and published) now, before the walk.
  if (!watch_root_)
    return kDefaultAsyncStepsPerCpuMs;
  for (const std::shared_ptr<async_call> &call : async_calls_) {
    if (!call->started())
      continue;
    const process *proc = procs_.find(call->pid());
    if (proc && !is_finished(proc->status) && !proc->async_steps_per_cpu_ms)
      return tree_rate();
  }
  return std::nullopt;
}

std::optional<double> async_scheduler::walk_rate(const process &proc, const async_call &call,
                                                 std::optional<double> tree) {
  if (!call.started())
    return std::nullopt; // queued: waiting for a thread isn't charged
  if (proc.async_steps_per_cpu_ms)
    return *proc.async_steps_per_cpu_ms;
  return tree; // nullopt: it started after the read, and is charged from the next drain on
}

void async_scheduler::check_charged(clock::time_point now) {
  // At a limit the process is killed (2.5), and its calls cancelled. Found again by pid, and
  // walked by index: cancelling may publish the rate, a write to the tree whose slots may reap.
  for (std::size_t k = 0; k < charged_.size(); ++k) {
    process *proc = procs_.find(charged_[k]);
    if (proc && !is_finished(proc->status))
      check_limits(*proc, now);
  }
}

void async_scheduler::cancel_async_calls(int pid) {
  const auto of_pid = [pid](const std::shared_ptr<async_call> &c) { return c->pid() == pid; };
  const std::size_t n =
      static_cast<std::size_t>(std::count_if(async_calls_.begin(), async_calls_.end(), of_pid));
  if (n == 0)
    return;
  // Out of the list first, then the rate: reading it may publish it, a write to the tree whose
  // slots may do anything, kill this process too (that kill finds no calls left to cancel, so it
  // doesn't read the rate again and recurse), and none of them runs mid-walk.
  // Each is claimed as it leaves the list (td 4.9, S0.9), so its completion, when it comes,
  // charges nothing more. And it is settled, with the error every await of it raises from now on
  // (another process's: a fork child's), however it awaits: parked in await or await-all, after
  // the cancel, or blocked in a generator's body. Settled before its cancel hook runs, so the
  // kernel's own settling, once told to stop, is ignored whenever it comes, work that never
  // settles once cancelled (async_start) is finished all the same, and a hook that throws
  // (against its contract) skips neither the settle nor the wake: it is reported once they are
  // done.
  std::vector<std::shared_ptr<async_call>> calls;
  calls.reserve(n); // so recording a claimed call can't fail
  std::exception_ptr hook_error;
  for (auto it = async_calls_.begin(); it != async_calls_.end();) {
    if (!of_pid(*it)) {
      ++it;
      continue;
    }
    std::shared_ptr<async_call> call = std::move(*it);
    it = async_calls_.erase(it);
    if (!call->closed_.exchange(true, std::memory_order_acq_rel)) {
      calls.push_back(call);
      const std::string &name = call->function_name();
      call->settle({},
                   std::make_exception_ptr(dsl_error(
                       "RuntimeError", name + ": cancelled: the process that made the call ended",
                       "async", {{"function", value_t(name)}})));
    }
    try {
      call->cancel();
    } catch (...) {
      if (!hook_error)
        hook_error = std::current_exception();
    }
  }
  // Another process may be waiting for one of them: a fork child awaiting the same future. It is
  // woken, and reads the call's outcome, the error above (S0.9). Woken before the rate is read:
  // a slot that throws when the rate is published must not leave it waiting for a call nothing
  // finishes again.
  for (const std::shared_ptr<async_call> &call : calls)
    wake_async_waiters(call->channel());
  process *proc = procs_.find(pid);
  const double rate = proc ? async_steps_per_cpu_ms(*proc) : 0.0;
  proc = procs_.find(pid);
  if (proc) {
    // What they ran so far stays charged; their results, when they come, are dropped.
    const auto now = std::chrono::steady_clock::now();
    for (const std::shared_ptr<async_call> &call : calls)
      detail::charge_async_call(*proc, *call, rate, true, now);
  }
  if (hook_error)
    std::rethrow_exception(hook_error);
}

void async_scheduler::cancel_async_calls_of(int pid) {
  const process *proc = procs_.find(pid);
  if (proc && !is_finished(proc->status))
    return; // live: its calls wake it when they finish, or its kill cancels them
  cancel_async_calls(pid);
}

double async_scheduler::async_steps_per_cpu_ms(const process &proc) {
  if (proc.async_steps_per_cpu_ms)
    return *proc.async_steps_per_cpu_ms;
  if (!watch_root_)
    return kDefaultAsyncStepsPerCpuMs;
  return tree_rate();
}

double async_scheduler::tree_rate() {
  // Read live (3.8): a change applies to the next charge. The tree is read again only when
  // something under the watch root changed since the last read (tree_changes), so the calls in
  // flight don't walk it at every charge.
  track_tree_changes();
  const bool counted = tree_changes_.root() == watch_root_; // else read every time
  const uint64_t seen = tree_changes_.count(); // before the read: a change during it reads again
  if (counted && rate_valid_ && seen == rate_seen_)
    return rate_;
  const double rate = async_steps_per_cpu_ms_from_state(*watch_root_, id_);
  if (!id_.empty() && rate != published_rate_) {
    publish_async_steps_per_cpu_ms(*watch_root_, id_, rate); // a tree write: its slots run now
    published_rate_ = rate;
  }
  rate_seen_ = seen;
  rate_valid_ = counted;
  rate_ = rate;
  return rate;
}

void async_scheduler::track_tree_changes() {
  // Counted while something reads the tree at every step: watches that resolve under the watch
  // root (one with a root of its own is counted in watch_roots_), or the rate of the calls in
  // flight. Otherwise nothing is connected, and a write under the root pays nothing for it.
  const bool needed = watch_root_ && ((!procs_.watchers().empty() && watch_roots_.uses_main()) ||
                                      !async_calls_.empty());
  cvc::state *const want = needed ? watch_root_ : nullptr;
  if (tree_changes_.root() == want)
    return;
  tree_changes_.watch(want);
  chain_valid_ = false; // connecting is no step's time
  rate_valid_ = false;
  watch_seen_ = tree_changes_.count() - 1; // poll the watches once: changes before weren't counted
}

void async_scheduler::set_watch_root(cvc::state *root) { set_watch_root(root, nullptr); }

void async_scheduler::set_watch_root(cvc::state *root, boost::shared_ptr<cvc::state> pin) {
  verify_pump_owner(*this, "async_scheduler::set_watch_root");
  if (root != watch_root_) {
    rate_valid_ = false;
    submit_valid_ = false;
    settings_changes_.clear(); // the node it holds is the old root's
    watch_roots_.invalidate(); // an entry whose root this is now counts under it
  }
  watch_root_ = root;
  track_tree_changes();
  // A host keeps its root alive; one a step gave is kept here (R0-mid). The old hold goes last,
  // once nothing is connected to what it held.
  watch_root_pin_.swap(pin);
}

namespace {
// A stack that holds a lock (a lock_body with its hold, or a lock_enter woken with a grant) can't
// be restored: no snapshot makes one, and its hold is no restored process's (protocol 5.11; LW-12).
// The program a running handler interrupted (saved_stack, MC.3) is checked too.
void refuse_held_locks(const process &proc) {
  for (const std::vector<eval_frame> *stack : {&proc.state.stack, &proc.saved_stack})
    for (const eval_frame &f : *stack) {
      const bool body = f.phase == eval_phase::lock_body;
      const bool enter = f.phase == eval_phase::lock_enter;
      if (!(body || enter) || f.extra_vals.size() < 7)
        continue;
      const std::size_t slot = body ? 6 : 3; // lock_frame_slot::hold / wait_or_outcome
      if (std::holds_alternative<int64_t>(f.extra_vals[slot].v))
        throw std::invalid_argument("restore: the process's stack holds a lock");
    }
}
} // namespace

int async_scheduler::restore(process_ptr proc) {
  verify_pump_owner(*this, "async_scheduler::restore");
  refuse_held_locks(*proc);
  return restore_at(std::move(proc), draw_pid(pid_source_, next_pid_), false, nullptr).pid;
}

process &async_scheduler::restore_at(process_ptr proc, int pid, bool ordered,
                                     intrinsics_context *ctx) {
  proc->pid = pid;
  // Parked again in the wait it was snapshotted in (MC.3), else ready. A receiver's wait gets a
  // count from this scheduler, as every park does: a delivery from another group names its wait by
  // it.
  const bool parked = !is_finished(proc->status) && detail::keep_park(*proc, true);
  if (!is_finished(proc->status))
    proc->status = parked ? process_status::waiting : process_status::ready;
  if (parked && proc->recv_path)
    proc->recv_seq = ++recv_clock_;
  // A restored process is a new one: no lock of the one it was made from comes with it.
  proc->locks.reset();
  proc->lock_waiting = false;
  proc->lock_deadline.reset();
  proc->lock_expired_pending = false;
  proc->inherited_priority = INT_MAX;
  proc->create_time = std::chrono::steady_clock::now();
  // Nor its hooks (Stage 3): a restored process is not movable, and no end hook follows it.
  proc->rebind = nullptr;
  proc->on_end = nullptr;
  // Its watches (MC.4) before it goes in the table: what may throw (the tree's lookups) comes
  // before anything is changed here.
  if (!proc->watch_handlers.empty() && !is_finished(proc->status))
    pin_restored_watches(*proc, ctx);
  if (!is_finished(proc->status))
    live_count_.fetch_add(1, std::memory_order_relaxed); // live_processes()
  // A kept pid (restore_family) may be below a live one: it goes in at its place.
  const process_ptr &added =
      ordered ? procs_.insert_ordered(std::move(proc), &rr_index_) : procs_.insert(std::move(proc));
  if (router_) // the app's directory, from its creation until its reap (exec_router.h)
    router_->directory().add(pid, route_self_, added->owner);
  if (!added->watch_handlers.empty())
    watch_roots_.invalidate();
  if (parked && added->recv_path)
    park_restored_receiver(*added);
  return *added;
}

void async_scheduler::pin_restored_watches(process &p, intrinsics_context *ctx) {
  // A watch resolves under its context's root (td 4.8). Given the context the host built for the
  // process (MC.7), that root, as state-watch pins it, and the watch is recorded in the context's
  // registry, so that state-unwatch finds it. Else a chrooted process's root is the node at its
  // root_path under the tree, made if it is missing and pinned, as the context's chroot does (one
  // create-or-get: a concurrent delete can't leave it unpinned); an unchrooted one's is the watch
  // root itself (null: resolved there; with no watch root yet, under the one set later).
  boost::shared_ptr<cvc::state> pin;
  const boost::shared_ptr<cvc::state> under = host_held(watch_root_);
  if (ctx && !ctx->root_pins.empty()) {
    pin = ctx->root_pins.back();
  } else if (!p.root_path.empty()) {
    // A chrooted process's watches with no tree to find its root in would resolve under whatever
    // root is set later, outside its chroot: refused, before anything here changes.
    if (!under)
      throw std::invalid_argument("restore: process " + std::to_string(p.pid) +
                                  " watches under its root " + p.root_path +
                                  ", and this scheduler has no watch root (set_watch_root)");
    pin = under->sharedChild(under, p.root_path);
  }
  for (auto &[id, entry] : p.watch_handlers) {
    entry.root = pin;
    // A change made since the snapshot is delivered: the poll reads a watch only after a write
    // under its root, so a value that changed before the restore is compared here, as a poll would.
    const boost::shared_ptr<cvc::state> &start = pin ? pin : under;
    if (!start)
      continue;
    if (const boost::shared_ptr<cvc::state> node = start->findDescendantShared(start, entry.path))
      if (std::string now = node->value(); now != entry.last_value) {
        entry.last_value = std::move(now);
        p.pending_watch_events.push_back({id});
      }
  }
  if (ctx)
    for (const auto &[id, entry] : p.watch_handlers)
      ctx->watches[id] = {entry.path, entry.handler, [] {}};
}

void async_scheduler::park_restored_receiver(process &p) {
  // A message already waiting on its key is the one its receive would have taken (a key homed in
  // another group has its queue at its home); else it waits, at the key's home if that is another
  // group's. The message leaves the queue only once the frame took it, so a throw loses nothing.
  const std::string key = *p.recv_path;
  const auto queue =
      homed_elsewhere(key, nullptr) ? pending_messages_.end() : pending_messages_.find(key);
  if (queue != pending_messages_.end() && !queue->second.empty()) {
    const value_t msg = queue->second.front();
    p.state.result = msg;
    if (!deliver_await(p.state, msg) && !p.state.stack.empty() &&
        !p.state.stack.back().results.empty())
      p.state.stack.back().results.back() = msg;
    p.recv_path.reset();
    p.recv_deadline.reset();
    procs_.set_status(p, process_status::ready);
    queue->second.pop_front();
    if (routing_on())
      pending_changed_.note(key, queue->second.size()); // MS-11
    if (queue->second.empty())
      pending_messages_.erase(queue);
    if (!channels_.empty())
      channel_popped(key, detail::message_bytes(msg)); // IO-1
  } else if (const channel_end *end = channel_closed(key)) {
    // Closed and drained (IO-1): answered as the close answered the receivers parked then.
    if (end->code == "done")
      wake_with(p, value_t());
    else
      raise_with(p, channel_closed_error("msg-recv", *end));
  } else if (routing_on()) {
    subscribe_if_remote(p, key);
  }
}

void async_scheduler::queue_watch_event(int pid, process::watch_event evt) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return;
  it->second->pending_watch_events.push_back(std::move(evt));
}

void async_scheduler::register_watch_handler(int pid, int watch_id, value_t handler,
                                             const std::string &path) {
  register_watch_handler(pid, watch_id, std::move(handler), path, nullptr);
}

void async_scheduler::register_watch_handler(int pid, int watch_id, value_t handler,
                                             const std::string &path,
                                             boost::shared_ptr<cvc::state> root) {
  verify_pump_owner(*this, "async_scheduler::register_watch_handler");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return;
  // The path resolves under the watch's own root when it has one (td 4.8), else under the watch
  // root.
  std::string initial;
  // Start-pinned: the entry holds its root, the host the watch root.
  if (const boost::shared_ptr<cvc::state> under = root ? root : host_held(watch_root_))
    if (const boost::shared_ptr<cvc::state> node = under->findDescendantShared(under, path))
      initial = node->value();
  it->second->watch_handlers[watch_id] = {std::move(handler), path, initial, std::move(root)};
  procs_.update(*it->second);
  watch_roots_.invalidate();
}

void async_scheduler::unregister_watch_handler(int pid, int watch_id) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return;
  it->second->watch_handlers.erase(watch_id);
  procs_.update(*it->second);
  watch_roots_.invalidate();
}

// ---------------------------------------------------------------------------
// Signal handling (same as sync)
// ---------------------------------------------------------------------------

void async_scheduler::handle_signal(process &proc) {
  if (proc.pending_signals.empty())
    return;

  std::string sig = proc.pending_signals.front();
  proc.pending_signals.erase(proc.pending_signals.begin());

  auto it = proc.signal_handlers.find(sig);
  if (it == proc.signal_handlers.end())
    return;

  proc.saved_stack = proc.state.stack;
  proc.saved_result = proc.state.result;
  proc.in_signal_handler = true;

  auto handler_env = environment::extend(proc.state.global_env);
  handler_env->set("__signal__", value_t(sig));

  proc.state.stack.clear();
  proc.state.stack.push_back({.expr = it->second, .env = handler_env});
  proc.state.done = false;
}

void async_scheduler::restore_from_signal(process &proc) {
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

void async_scheduler::poll_watches() {
  // Only the processes with watches, and only the watches under a root whose tree changed since
  // the last poll (tree_changes). A watch resolves under its own root (a chrooted context's) or
  // the watch root, and each root is counted on its own (td 4.8, S0.5). A value the poll finds
  // changed queues a watch event.
  const std::vector<process *> &watchers = procs_.watchers();
  if (watchers.empty()) {
    if (!watch_roots_.empty()) {
      watch_roots_.clear(); // no slot on the tree while nothing watches it
      chain_valid_ = false;
    }
  } else if (watch_roots_.sync(watchers, watch_root_)) {
    chain_valid_ = false; // connecting is no step's time
  }
  if (watch_root_)
    track_tree_changes();
  if (watchers.empty())
    return;
  bool main_moved = false;
  if (watch_root_ && watch_roots_.uses_main()) {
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

void async_scheduler::handle_watch_event(process &proc) {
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

  proc.saved_stack = proc.state.stack;
  proc.saved_result = proc.state.result;
  proc.in_watch_handler = true;

  // Directly apply the closure: create env extending the closure's
  // captured env with params bound.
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

bool async_scheduler::send_signal(int pid, const std::string &signal) {
  verify_pump_owner(*this, "async_scheduler::send_signal");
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
// Resource limits (same as sync)
// ---------------------------------------------------------------------------

void async_scheduler::check_limits(process &proc) { check_limits(proc, clock::now()); }

void async_scheduler::check_limits(process &proc, clock::time_point now) {
  if (proc.max_steps > 0 && proc.step_count() >= proc.max_steps) {
    kill_process(proc, "max_steps_exceeded");
    return;
  }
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
  if (proc.max_messages > 0 && proc.message_count >= proc.max_messages) {
    kill_process(proc, "message_limit_exceeded");
    return;
  }
  if (proc.max_message_bytes > 0 && proc.message_bytes >= proc.max_message_bytes) {
    kill_process(proc, "message_bytes_exceeded");
    return;
  }
}

// ---------------------------------------------------------------------------
// Process lifecycle (same as sync)
// ---------------------------------------------------------------------------

void async_scheduler::terminate_process(process &proc, value_t result) {
  if (!is_finished(proc.status))
    live_count_.fetch_sub(1, std::memory_order_relaxed); // live_processes()
  procs_.set_status(proc, process_status::terminated);
  // Its locks go before on_complete runs (design 5.6); a hold left now is a leak, counted.
  if (const detail::lock_test_hooks *hooks = home_ ? home_->manager().test_hooks() : nullptr;
      hooks && hooks->before_terminate_end)
    hooks->before_terminate_end(proc);
  if (proc.locks && home_)
    home_->process_ended(proc, false);
  proc.exit_code = std::move(result);
  proc.state.stats.mark_complete();
  // Stage 3 (S3-Q7): every end, after the lock end. The hook may reap the process (or write the
  // tree, whose slots reap): it is held across what follows (R3a F1).
  const process_ptr held = proc.on_end ? hold(proc.pid) : nullptr;
  if (proc.on_end)
    run_on_end(proc);
  if (proc.on_complete) {
    proc.on_complete(proc.exit_code);
  }
  release_if_idle(proc);
}

void async_scheduler::kill_process(process &proc, const std::string &reason) {
  const int pid = proc.pid;
  // Its kernels see cancelled(), and their results are dropped. Cancelling can throw (a cancel
  // hook, against its contract; the rate's publication, which runs the tree's slots): the process
  // is killed all the same, and the exception reported after (R0-final), as a kill whose locks'
  // release throws leaves its process killed. It must not run on with its calls cancelled.
  std::exception_ptr cancel_error;
  try {
    cancel_async_calls(pid);
  } catch (...) {
    cancel_error = std::current_exception();
  }
  // Cancelling may publish the rate, a write to the tree whose slots may have ended (or reaped)
  // the process meanwhile: that stands.
  process *const p = procs_.find(pid);
  if (p && !is_finished(p->status)) {
    live_count_.fetch_sub(1, std::memory_order_relaxed); // live_processes()
    procs_.set_status(*p, process_status::killed);
    if (p->locks && home_)
      home_->process_ended(*p, true); // a kill or a budget: the sections it was in are abandoned
    p->exit_error = reason;
    p->state.stats.mark_complete();
    // Stage 3 (S3-Q7): every end, after the lock end; held across the hook, which may reap it
    // (R3a F1: a host's kill, kill_owner, a budget, a teardown).
    const process_ptr held = p->on_end ? hold(pid) : nullptr;
    if (p->on_end)
      run_on_end(*p);
    release_if_idle(*p);
  }
  // A killed process waiting on a key homed elsewhere unsubscribes there (S2b.4; a group's
  // teardown's kills, after leave_router).
  if (!remote_waits_.empty())
    end_remote_wait(pid);
  if (cancel_error)
    std::rethrow_exception(cancel_error);
}

void async_scheduler::fail_process(process &proc, value_t exc, std::exception_ptr original) {
  if (!is_finished(proc.status))
    live_count_.fetch_sub(1, std::memory_order_relaxed); // live_processes()
  procs_.set_status(proc, process_status::failed);
  if (proc.locks && home_)
    home_->process_ended(proc, true);
  proc.exit_error = exception_summary(exc);
  proc.exit_exception = std::move(exc);
  proc.exit_original = std::move(original);
  proc.state.stats.mark_complete();
  // Stage 3 (S3-Q7): every end, after the lock end; held across the hook (R3a F1).
  const process_ptr held = proc.on_end ? hold(proc.pid) : nullptr;
  if (proc.on_end)
    run_on_end(proc);
  release_if_idle(proc);
}

process_ptr async_scheduler::hold(int pid) const {
  const auto it = procs_.all().find(pid);
  return it == procs_.all().end() ? nullptr : it->second;
}

void async_scheduler::release_if_idle(process &proc) {
  // What it leaked is garbage now (heap.h): noted in this scheduler's registry when it has one
  // (S1.1), so a host's kill(pid) between pumps notes the group's, not the host thread's.
  note_process_exit(*evaluator_.context().registry);
  // A process stepping right now (one that killed itself) is released once its step is over.
  if (proc.pid != current_pid_)
    proc.release_state();
}

bool async_scheduler::pause(int pid) {
  verify_pump_owner(*this, "async_scheduler::pause");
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
  procs_.set_status(proc, process_status::paused);
  return true;
}

bool async_scheduler::resume(int pid) {
  verify_pump_owner(*this, "async_scheduler::resume");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (proc.status != process_status::paused)
    return false;
  procs_.set_status(proc, process_status::ready);
  return true;
}

bool async_scheduler::freeze(int pid) {
  verify_pump_owner(*this, "async_scheduler::freeze");
  process *const p = procs_.find(pid);
  if (!p || p->table.frozen || is_finished(p->status) || p->status == process_status::running ||
      check_not_current(*p) != move_refusal::none)
    return false;
  procs_.set_frozen(*p, true); // out of the run queue; its waits stay indexed
  return true;
}

bool async_scheduler::thaw(int pid) {
  verify_pump_owner(*this, "async_scheduler::thaw");
  process *const p = procs_.find(pid);
  if (!p || !p->table.frozen || is_finished(p->status))
    return false;               // an ended one (killed while frozen) is no longer frozen
  procs_.set_frozen(*p, false); // back in the run queue if a wake readied it meanwhile
  return true;
}

bool async_scheduler::is_frozen(int pid) const {
  const process *const p = procs_.find(pid);
  return p && p->table.frozen && !is_finished(p->status);
}

bool async_scheduler::kill(int pid) { return kill(pid, "killed_by_user"); }

bool async_scheduler::kill(int pid, const std::string &reason) {
  check_not_in_kernel("async_scheduler::kill");
  verify_pump_owner(*this, "async_scheduler::kill");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  auto &proc = *it->second;
  if (is_finished(proc.status))
    return false;
  kill_process(proc, reason);
  return true;
}

int async_scheduler::kill_owner(const std::string &owner) {
  verify_pump_owner(*this, "async_scheduler::kill_owner");
  // The owner's live processes first, then each by its pid (S1.4; reap is the model): a kill can
  // publish the step rate, whose tree slots may reap or submit processes, so the loop never ranges
  // over the table itself. One ended or reaped meanwhile is passed over, and one submitted
  // meanwhile is not killed. Every kill is tried; the first that threw is rethrown after the rest,
  // its process killed all the same (kill_process).
  std::vector<int> pids;
  for (const auto &[pid, proc] : procs_.all())
    if (proc->owner == owner && !is_finished(proc->status))
      pids.push_back(pid);
  int killed = 0;
  std::exception_ptr first_error;
  for (const int pid : pids) {
    process *const p = procs_.find(pid);
    if (!p || is_finished(p->status))
      continue;
    try {
      kill_process(*p, "owner_reaped");
    } catch (...) {
      if (!first_error)
        first_error = std::current_exception();
    }
    ++killed;
  }
  if (first_error)
    std::rethrow_exception(first_error);
  return killed;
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

bool async_scheduler::snapshot(int pid, cvc::state &node, bool by_verb) const {
  const auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  if (!channel_wait_refusal(*it->second, by_verb).empty())
    return false; // IO-1 and IO-2: the codec carries no channel flow or stdio binding yet
  if (handles_.started_by(pid))
    return false; // IO-9b: a program it started stays with this host
  encode_process(node, *it->second);
  return true;
}

std::string async_scheduler::channel_wait_refusal(const process &p, bool by_verb,
                                                  bool host_stdio) const {
  // IO-2's own Q6 (b): a binding names keys of this host's edge, which a snapshot can't carry.
  // The verb takes one that names nothing else (only_host_edge), since its restore gives the
  // process a binding again, but not a read of the edge's stdin under way: that key may have no
  // state yet, and a snapshot can't carry the wait.
  if (p.stdio && p.stdio->any_bound() && !(host_stdio && p.stdio->host_edge())) {
    if (!by_verb || !only_host_edge(*p.stdio))
      return "has a stdio binding (its stdin, stdout or stderr is bound; a snapshot can't carry "
             "it yet)";
    if (p.status == process_status::waiting && p.recv_path &&
        host_edge_key(p.stdio.get(), *p.recv_path))
      return "waits on its host's " + *p.recv_path +
             " (a snapshot can't carry a wait on the edge yet)";
  }
  if (channels_.empty())
    return {};
  if (const std::string *on = channels_.parked_on(p.pid); on && parked_sender(p, *on))
    return "is a sender parked on the full channel " + *on +
           " (a snapshot can't carry channel flow yet)";
  if (p.status == process_status::waiting && p.recv_path && channels_.find(*p.recv_path))
    return "waits on the channel " + *p.recv_path +
           ", which has a policy or an end (a snapshot can't carry them yet)";
  return {};
}

int async_scheduler::restore(cvc::state &node, environment_ptr natives) {
  return restore_with(
      node, [&natives](const process &) { return restore_env{natives, nullptr, nullptr}; });
}

int async_scheduler::restore_with(cvc::state &node, const restore_env_fn &env_for) {
  verify_pump_owner(*this, "async_scheduler::restore");
  // The decode tracks class scopes in its evaluation context's registry.
  std::vector<decoded_scope> scopes;
  process_ptr proc = decode_process(node, &evaluator_.context(), &scopes);
  refuse_held_locks(*proc);
  proc->pid = draw_pid(pid_source_, next_pid_); // what env_for sees is the process as it will be
  restore_env env = env_for ? env_for(*proc) : restore_env{};
  rebind_natives(std::span<const process_ptr>(&proc, 1),
                 std::span<const environment_ptr>(&env.env, 1), scopes);
  if (env.keep_alive)
    proc->keep_alive = std::move(env.keep_alive);
  if (env.account) // SH17f: charged to its host's frame account, as a new process is
    adopt_account(*proc, env.account);
  if (env.admit) // the restore verb: what its restorer gives the process, or a refusal
    env.admit(*proc);
  const int pid = proc->pid;
  return restore_at(std::move(proc), pid, false, env.context).pid;
}

namespace {
// Whether `key` is `root` or under it (the root, a '.', then more): a family's channel key.
bool key_under(const std::string &key, const std::string &root) {
  return key.size() >= root.size() && key.compare(0, root.size(), root) == 0 &&
         (key.size() == root.size() || key[root.size()] == '.');
}
bool key_under_any(const std::string &key, std::span<const std::string> roots) {
  return std::any_of(roots.begin(), roots.end(),
                     [&](const std::string &root) { return key_under(key, root); });
}
} // namespace

family_check async_scheduler::can_snapshot(std::span<const int> pids,
                                           const family_options &opts) const {
  family_check out;
  const auto refuse = [&out](move_refusal why, int pid, const std::string &what) {
    out.what = why;
    out.pid = pid;
    out.message = "snapshot: pid " + std::to_string(pid) + " " + what;
    return out;
  };
  // Between steps only: the walk reads use counts, and a stepping process's temporaries are C++
  // locals it can't see (heap.h).
  verify_pump_owner(*this, "async_scheduler::can_snapshot");
  if (current_pid_ >= 0 || procs_.runner())
    return refuse(move_refusal::current, current_pid_ >= 0 ? current_pid_ : procs_.runner()->pid,
                  "is being stepped (a snapshot is taken between steps)");
  // S3a's single checks, composed for a snapshot (S3-Q7): a copy of the family, between steps.
  std::vector<const process *> members;
  std::unordered_set<int> in_family;
  for (const int pid : pids) {
    if (!in_family.insert(pid).second)
      continue; // named twice: one member
    const process *const p = procs_.find(pid);
    if (!p)
      return refuse(move_refusal::unknown, pid, "is not here");
    if (const move_refusal r = check_not_current(*p); r != move_refusal::none)
      return refuse(r, pid, r == move_refusal::current ? "is being stepped" : "is to be reaped");
    if (check_data_work(*p) == move_refusal::data_work) // a script being read is written
      return refuse(move_refusal::data_work, pid, "has deep-data work in flight");
    if (check_async_calls(*p) != move_refusal::none)
      return refuse(move_refusal::async_call, pid, "has an async call in flight");
    if (check_locks(*p) == move_refusal::lock_wait)
      return refuse(move_refusal::lock_wait, pid, "waits for a lock");
    if (detail::lock_home::holds_locks(*p)) // never carried, whatever a move does with one
      return refuse(move_refusal::holder, pid,
                    "holds locks: " + detail::lock_home::describe_holds(*p));
    // IO-9b: a program it started runs on in this host, its channels with it.
    if (const host_handle *h = handles_.started_by(pid))
      return refuse(move_refusal::os_process, pid,
                    "has a live program (" + h->name + "), which stays with its host");
    // IO-1 and IO-2: the codec carries no channel flow (channel_flow.h) or stdio binding yet, so
    // neither a parked sender, a receiver waiting on a key with a policy or an end, nor a bound
    // process can be written.
    if (std::string why = channel_wait_refusal(*p, opts.by_verb, opts.host_stdio); !why.empty())
      return refuse(move_refusal::channel_flow, pid, why);
    members.push_back(p);
  }
  // IO-9b: so does a program whose channels are the family's, whoever started it.
  if (!handles_.empty() && !members.empty())
    for (const std::string &root : opts.key_roots)
      if (const host_handle *h = handles_.under(root))
        return refuse(move_refusal::os_process, members.front()->pid,
                      "is of a family with a live program (" + h->name +
                          "), which stays with its host");
  if (!channels_.empty() && !members.empty())
    for (const auto &[key, e] : channels_.all())
      if (key_under_any(key, opts.key_roots))
        return refuse(move_refusal::channel_flow, members.front()->pid,
                      "is of a family whose channel " + key +
                          " has a policy or an end (a snapshot can't carry them yet)");
  // The isolation walk, in reach mode (S3-Q2): nothing a member holds may be reached by a process
  // outside the family. The messages waiting on the family's keys travel with it, so they count
  // as its own; those on other keys, and the tracked broadcasts' copies, are outsiders' values.
  std::vector<value_t> own, others;
  for (const auto &[key, queue] : pending_messages_) {
    std::vector<value_t> &into = key_under_any(key, opts.key_roots) ? own : others;
    into.insert(into.end(), queue.begin(), queue.end());
  }
  for (const auto &[id, broadcast] : tracked_)
    others.push_back(broadcast.value);
  std::vector<const process *> outsiders;
  outsiders.reserve(procs_.size());
  for (const auto &[pid, pp] : procs_.all())
    if (!in_family.count(pid))
      outsiders.push_back(pp.get());
  isolation_options walk;
  walk.how = isolation_options::mode::reach;
  walk.max_nodes = opts.max_nodes;
  walk.extra_roots = own;
  walk.outsiders = outsiders;
  walk.outsider_values = others;
  const isolation_report r = check_isolated(members, walk);
  if (r)
    return out;
  out.what = move_refusal::shared;
  out.pid = r.pid;
  out.outsider = r.outsider;
  std::string m = r.message(); // "move: pid 12 shares a list with pid 7 (global_env.acc[3])"
  if (m.rfind("move: ", 0) == 0)
    m.replace(0, 4, "snapshot");
  if (r.what == isolation_report::verdict::shared && r.outsider < 0)
    m += ", which a message waiting on another key, or a tracked broadcast, holds";
  out.message = std::move(m);
  return out;
}

family_check async_scheduler::snapshot_family(std::span<const int> pids, cvc::state &node,
                                              const family_options &opts) const {
  const family_check check = can_snapshot(pids, opts);
  if (!check.ok())
    return check;
  std::vector<const process *> members;
  std::unordered_set<int> in_family;
  for (const int pid : pids)
    if (in_family.insert(pid).second)
      members.push_back(procs_.find(pid));
  // Which members shared one context (their natives are bound to it): those with one keep_alive;
  // a fork family, which keeps its parent's keep_alive (null for a host's) and has its natives in
  // its global scope's copy; and those that ran with one environment (one global scope, so one set
  // of natives). Both a fork and a spawn set parent_pid, and a spawn with no spawn context leaves
  // keep_alive null: a fork child is the one that shares its parent's program (fork copies
  // root_expr's list; a spawn parses its script), so a spawned child gets its own environment,
  // not its parent's natives. Each group is named by its first member's index, so a restore
  // builds its context once, for all of them.
  const auto same_program = [](const process &a, const process &b) {
    const auto *x = std::get_if<list_ptr>(&a.state.root_expr.v);
    const auto *y = std::get_if<list_ptr>(&b.state.root_expr.v);
    return x && y && *x && *x == *y;
  };
  std::vector<std::size_t> contexts(members.size());
  for (std::size_t i = 0; i < members.size(); ++i)
    contexts[i] = i;
  const auto group_of = [&](std::size_t i) {
    while (contexts[i] != i)
      i = contexts[i];
    return i;
  };
  for (std::size_t i = 0; i < members.size(); ++i) {
    for (std::size_t j = 0; j < i; ++j) {
      const process &a = *members[i], &b = *members[j];
      const bool forked = (a.parent_pid == b.pid || b.parent_pid == a.pid) && same_program(a, b);
      const bool shared = (a.keep_alive == b.keep_alive && (a.keep_alive || forked)) ||
                          (a.state.global_env && a.state.global_env == b.state.global_env);
      if (!shared)
        continue;
      const std::size_t x = group_of(i), y = group_of(j);
      contexts[std::max(x, y)] = std::min(x, y); // the group keeps its first member's index
    }
  }
  for (std::size_t i = 0; i < members.size(); ++i)
    contexts[i] = group_of(i);
  // The family's keys, sorted (a map's order is unspecified: a snapshot of one state is always
  // written alike), each with its messages oldest first.
  std::vector<family_messages> pending;
  for (const auto &[key, queue] : pending_messages_)
    if (!queue.empty() && key_under_any(key, opts.key_roots))
      pending.push_back({key, std::vector<value_t>(queue.begin(), queue.end())});
  std::sort(pending.begin(), pending.end(),
            [](const family_messages &a, const family_messages &b) { return a.key < b.key; });
  family_check out = check;
  try {
    encode_family(node, members, pending, contexts);
  } catch (const std::runtime_error &e) { // a value the codec refuses (a closure generator)
    out.what = move_refusal::unwritable;
    out.message = e.what();
    return out;
  }
  for (const family_messages &m : pending)
    out.carried[m.key] = m.messages.size();
  return out;
}

family_restored async_scheduler::restore_family(cvc::state &node, const restore_env_fn &env_for,
                                                family_pids pids) {
  verify_pump_owner(*this, "async_scheduler::restore_family");
  family_restored out;
  const auto refuse = [&out](std::string why) {
    out.refused = "restore_family: " + std::move(why);
    out.pid_map.clear(); // nothing restored: no map
    out.pids.clear();
    return out;
  };
  decoded_family family = decode_family(node, &evaluator_.context());
  const std::size_t n = family.members.size();
  // Everything that can refuse comes first, before anything here changes (the pid source moving
  // past kept pids aside, which is harmless), so a refusal restores nothing.
  for (const process_ptr &p : family.members)
    refuse_held_locks(*p);
  std::vector<int> at(n, -1);
  if (pids == family_pids::keep) {
    int top = 0;
    for (const process_ptr &p : family.members) {
      if (p->pid <= 0 || p->pid == std::numeric_limits<int>::max())
        return refuse("pid " + std::to_string(p->pid) + " can't be kept");
      top = std::max(top, p->pid);
    }
    // The pid source draws past the kept pids first (process_table::insert's rule), so no other
    // group draws one of them from now on; then each is checked against what was drawn before.
    if (pid_source_) {
      int cur = pid_source_->load(std::memory_order_relaxed);
      while (cur <= top &&
             !pid_source_->compare_exchange_weak(cur, top + 1, std::memory_order_relaxed))
        ;
    } else {
      next_pid_ = std::max(next_pid_, top + 1);
    }
    for (std::size_t i = 0; i < n; ++i) {
      const int pid = family.members[i]->pid;
      if (procs_.find(pid) || std::find(at.begin(), at.end(), pid) != at.end() ||
          (router_ && router_->directory().find(pid)))
        return refuse("pid " + std::to_string(pid) + " is taken");
      at[i] = pid;
    }
  }
  // Each group of members that shared a context gets one environment, built by its host for the
  // group's first member, which holds the decoded process with its pid here.
  std::vector<restore_env> envs(n);
  std::vector<environment_ptr> natives(n);
  for (std::size_t i = 0; i < n; ++i) {
    process &p = *family.members[i];
    const std::size_t g = family.contexts[i] <= i ? family.contexts[i] : i;
    if (pids == family_pids::remap)
      at[i] = draw_pid(pid_source_, next_pid_);
    out.pid_map[p.pid] = at[i];
    p.pid = at[i];
    envs[i] = g == i ? (env_for ? env_for(p) : restore_env{}) : envs[g];
    natives[i] = envs[i].env;
  }
  for (std::size_t i = 0; i < n; ++i) {
    // A chrooted member's watches need a tree to find its root in: refused here, not part-way.
    const process &p = *family.members[i];
    const intrinsics_context *ctx = envs[i].context;
    if (!p.watch_handlers.empty() && !is_finished(p.status) && !p.root_path.empty() &&
        !(ctx && !ctx->root_pins.empty()) && !watch_root_)
      return refuse("pid " + std::to_string(p.pid) + " watches under its root " + p.root_path +
                    ", and this scheduler has no watch root (set_watch_root)");
  }
  rebind_natives(family.members, natives, family.scopes);
  // The messages that waited on the family's keys wait here again, before the members come, so a
  // restored receiver takes the first; a receiver already here takes them as a send would. One
  // homed in another group goes there as a copy: in the walk it may share lists with a member.
  for (family_messages &m : family.pending)
    for (value_t &msg : m.messages) {
      if (group_ref home; routing_on() && homed_elsewhere_slow(m.key, &home))
        send_routed_copy(std::move(home), m.key, msg);
      else
        deliver_home(m.key, msg, /*uncapped=*/true, /*tee=*/false);
    }
  std::unordered_map<int, int> by_old; // the snapshot's pid -> here, for the parent links
  for (const auto &[from, to] : out.pid_map)
    by_old.emplace(from, to);
  for (std::size_t i = 0; i < n; ++i) {
    process_ptr &p = family.members[i];
    if (const auto parent = by_old.find(p->parent_pid); parent != by_old.end())
      p->parent_pid = parent->second; // a link inside the family follows the remap
    else if (pids == family_pids::remap)
      p->parent_pid = -1; // one outside it would name whoever has that pid here
    if (envs[i].keep_alive)
      p->keep_alive = envs[i].keep_alive; // a group's members share it, as they did
    if (envs[i].account)
      adopt_account(*p, envs[i].account); // and its frame account (SH17f)
    process &added = restore_at(std::move(p), at[i], /*ordered=*/true, envs[i].context);
    if (!is_finished(added.status))
      procs_.set_frozen(added, true); // restored frozen: the host thaws the family
    out.pids.push_back(at[i]);
  }
  return out;
}

std::vector<family_messages> async_scheduler::take_pending_messages(
    std::span<const std::string> key_roots,
    const std::unordered_map<std::string, std::size_t> &carried) {
  verify_pump_owner(*this, "async_scheduler::take_pending_messages");
  std::vector<family_messages> since;
  for (auto it = pending_messages_.begin(); it != pending_messages_.end();) {
    if (!key_under_any(it->first, key_roots)) {
      ++it;
      continue;
    }
    std::deque<value_t> &q = it->second;
    const auto c = carried.find(it->first);
    const std::size_t drop = std::min(q.size(), c == carried.end() ? std::size_t{0} : c->second);
    if (drop < q.size())
      since.push_back({it->first, std::vector<value_t>(
                                      q.begin() + static_cast<std::ptrdiff_t>(drop), q.end())});
    if (routing_on())
      pending_changed_.note(it->first, 0); // MS-11
    it = pending_messages_.erase(it);
  }
  std::sort(since.begin(), since.end(),
            [](const family_messages &a, const family_messages &b) { return a.key < b.key; });
  return since;
}

std::size_t async_scheduler::moved_away(std::span<const int> pids, const std::string &place,
                                        const std::unordered_map<int, int> &pid_map) {
  if (!router_)
    return 0;
  std::size_t written = 0;
  for (const int pid : pids) {
    // Only a pid of this scheduler's (its copy, killed, not yet reaped): another group's entry is
    // that group's.
    const std::optional<directory_entry> e = router_->directory().find(pid);
    if (!e || e->moved || e->group != route_self_)
      continue;
    const auto to = pid_map.find(pid);
    if (router_->directory().move_away(pid, place, to == pid_map.end() ? pid : to->second))
      ++written;
  }
  return written;
}

int async_scheduler::fork(int pid) {
  verify_pump_owner(*this, "async_scheduler::fork");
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

  int child_pid = draw_pid(pid_source_, next_pid_);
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
  child->stdio = parent.stdio;           // IO-2: a fork keeps its parent's stdin, stdout and stderr
  adopt_account(*child, parent.account); // the parent's frame budget
  child->priority_floor = parent.priority_floor; // design 7.2: fork copies the floor
  child->priority_floor_explicit = parent.priority_floor_explicit;
  child->max_steps = parent.max_steps;
  child->max_time = parent.max_time;
  child->max_step_time = parent.max_step_time;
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
  // Not its rebind or on_end (Stage 3, S3-Q5): a fork child shares its frames, so never moves.

  child->state.root_expr = parent.state.root_expr;
  child->state.result = parent.state.result;
  child->state.done = parent.state.done;
  child->state.stack = parent.state.stack;
  child->state.user_macros = parent.state.user_macros;
  child->state.data_step_nodes = parent.state.data_step_nodes;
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

  parent.state.result = value_t(static_cast<int64_t>(child_pid));
  child->state.result = value_t(static_cast<int64_t>(0));

  procs_.insert(std::move(child));
  live_count_.fetch_add(1, std::memory_order_relaxed); // live_processes()
  if (router_) // the app's directory, from its creation until its reap (exec_router.h)
    router_->directory().add(child_pid, route_self_, parent.owner);
  return child_pid;
}

// ---------------------------------------------------------------------------
// Process control setters
// ---------------------------------------------------------------------------

bool async_scheduler::set_priority(int pid, int priority) {
  verify_pump_owner(*this, "async_scheduler::set_priority");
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
// Priorities (docs/STATE_EXEC_LOCKS.md 7.4; the sync scheduler's, on the same table)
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

std::optional<priority_info> async_scheduler::get_priority(int pid) const {
  const process *p = procs_.find(pid);
  if (!p)
    return std::nullopt;
  return priority_info{p->priority, reported_effective(*p, policy_), detail::floor_of(*p), policy_,
                       p->priority_floor_explicit};
}

priority_change async_scheduler::set_priority_checked(int caller_pid, int pid, int priority) {
  verify_pump_owner(*this, "async_scheduler::set_priority_checked");
  const process *caller = procs_.find(caller_pid);
  if (!caller)
    return priority_change::unknown;
  if (const process *target = procs_.find(pid)) {
    const priority_change r =
        detail::check_priority_change(*caller, *target, priority, live_in(procs_));
    if (r == priority_change::applied)
      set_priority(pid, priority);
    return r;
  }
  // S2c (S2-Q8, LG-4): a pid in another group of the caller's owner, by its directory entry (never
  // home_of: RT-1). The caller's side checks the published row: a refusal is the caller's
  // PermissionError. A pid made since its group's last publish has no row yet: posted, and the
  // target's check decides. A moved-away pid is unknown until Stage M forwards the checked kind
  // (D6). `applied` means requested, as kill's #t does across groups.
  const std::optional<directory_entry> e =
      router_ && !caller->owner.empty() ? router_->directory().find(pid) : std::nullopt;
  if (!e || e->moved || e->owner != caller->owner)
    return priority_change::unknown;
  caller_identity who = detail::identity_of(*caller);
  // An entry naming this group is a pid on its way in (a spawn or an adopt queued here): its row,
  // if any, is an arriving one, and the command queues behind it (control_as's R3-mid C-3).
  if (const std::optional<published_process> row = router_->info(pid)) {
    const priority_change r = detail::check_priority_change(who, *row, priority);
    if (r != priority_change::applied)
      return r;
  }
  control_cmd cmd;
  cmd.what = control_cmd::kind::set_priority_as;
  cmd.value = priority;
  cmd.caller = std::make_shared<const caller_identity>(std::move(who));
  // Posted with no lock held (the router follows the directory, and a move's forwarding).
  return router_->post_control(pid, std::move(cmd)) ? priority_change::applied
                                                    : priority_change::unknown;
}

std::optional<priority_info> async_scheduler::get_priority_as(int caller_pid, int pid) const {
  if (caller_pid == pid || procs_.find(pid)) {
    if (caller_pid != pid) { // a caller's own pid is always visible to it
      const process *caller = procs_.find(caller_pid);
      const process *target = procs_.find(pid);
      if (!caller || !target || !detail::visible_to(*caller, *target, live_in(procs_)))
        return std::nullopt;
    }
    return get_priority(pid);
  }
  // S2c (S2-Q8): a pid in another group, by set_priority_checked's rule, from its published row
  // (S2-Q9: as of its group's last publish); nil before its first one.
  const process *caller = procs_.find(caller_pid);
  const std::optional<directory_entry> e =
      caller && router_ && !caller->owner.empty() ? router_->directory().find(pid) : std::nullopt;
  if (!e || e->moved || e->owner != caller->owner)
    return std::nullopt;
  const std::optional<published_process> row = router_->info(pid);
  if (!row || !detail::visible_to(detail::identity_of(*caller), *row))
    return std::nullopt;
  return priority_info{row->base_priority, row->effective_priority, row->floor, row->policy,
                       row->floor_explicit};
}

bool async_scheduler::set_priority_floor(int pid, int floor) {
  verify_pump_owner(*this, "async_scheduler::set_priority_floor");
  process *p = procs_.find(pid);
  if (!p)
    return false;
  p->priority_floor = floor;
  p->priority_floor_explicit = true;
  procs_.bump_generation(); // S2b.3: the floor is in its published row, and no update() ran
  return true;
}

void async_scheduler::note_priority_clamped() {
  // The count is the record: state_exec has no log sink to tell once (gap G-5).
  ++priority_clamped_;
}

bool async_scheduler::post_control(int pid, control_cmd cmd) {
  // Any thread. Queued in the ordered ingress, in post order with the messages and router entries
  // (S2b.1), and applied by the next drain, on the scheduler thread (apply_control): the posting
  // thread may not read procs_, so an unknown pid is found, and refused, there. Never capped.
  // Notified under the lock, as post_message is.
  group_ref moved;
  const bool queued = post_control_here(pid, cmd, moved);
  if (!moved)
    return queued;
  // By the posting thread, outside the mutex: it queues there behind the adopt and the commands
  // that went with it, so one poster's commands for one pid keep their order (a chain of moves
  // redirects again).
  return post_on(moved, pid, std::move(cmd));
}

bool async_scheduler::post_control_here(int pid, control_cmd &cmd, group_ref &moved) {
  std::lock_guard<std::mutex> lock(ingress_mutex_);
  // Stage 3 (R3-mid C-2): a pid that moved on goes on where it went, posted by the caller. Counted
  // as forwarded here, where this scheduler is known alive (a target closed since refuses it).
  if (!moved_to_.empty() && follows_pid(cmd.what))
    if (const auto it = moved_to_.find(pid); it != moved_to_.end()) {
      moved = it->second;
      move_counts_.forwarded.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
  ingress_.emplace_back(std::in_place_type<posted_control>, pid, std::move(cmd));
  controls_waiting_.fetch_add(1, std::memory_order_release);
  if (destroying_)
    return false; // a done the destructor calls posted this: the destructor refuses it next
  ingress_pending_.store(true, std::memory_order_seq_cst);
  notify_work();
  return true;
}

void async_scheduler::apply_control(int pid, control_cmd &cmd, bool &counted_out) {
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
  // Stage 3 (S3-Q7): a pid that moved on is posted on to where it went, its done with it (the
  // moved-to map). A query and kill_owner name no process.
  if (moved_count_.load(std::memory_order_relaxed) != 0 && follows_pid(cmd.what) &&
      !procs_.find(pid)) {
    if (group_ref to = moved_to(pid)) {
      forward_control(pid, cmd, std::move(to), counted_out);
      return;
    }
  }
  // Stage M (MC.8): a pid whose family moved to another host is the router's forwarder's (the
  // host's way there), and its done hears what the forwarder answered.
  // The copy left here (killed, not yet reaped) is not the process either.
  if (const process *here = router_ && follows_pid(cmd.what) ? procs_.find(pid) : nullptr;
      router_ && follows_pid(cmd.what) && (!here || is_finished(here->status)))
    if (const std::optional<directory_entry> e = router_->directory().find(pid); e && e->moved) {
      const bool forwarded = router_->forward_moved_away(*e, cmd); // a throw: refused by the batch
      // A set_priority_as, which the forwarder does not take (control_cmd), is settled false and
      // counted as a refusal at its target is (S2-Q8; R2b N-1).
      if (!forwarded && cmd.what == control_cmd::kind::set_priority_as)
        ingress_counts_.priority_refused.fetch_add(1, std::memory_order_relaxed);
      settle(forwarded);
      return;
    }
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
      kill_owner(cmd.owner); // S2b (S2-Q8): pool.kill_owner's command; the pid is not read
      applied = true;
      break;
    case control_cmd::kind::move:
      applied = cmd.move && apply_move(pid, *cmd.move); // Stage 3 (S3-Q7)
      break;
    case control_cmd::kind::set_priority_as: {
      // S2c (S2-Q8): a program's set-priority from another group, checked again here against the
      // live table. A refusal here is silent and counted in priority_refused, not control_refused
      // (a command refused before this check, by a throw or the destructor, is counted there).
      const process *target = cmd.caller ? procs_.find(pid) : nullptr;
      if (target && !is_finished(target->status) &&
          detail::check_priority_change(*cmd.caller, *target, cmd.value) ==
              priority_change::applied)
        applied = set_priority(pid, cmd.value);
      else
        ingress_counts_.priority_refused.fetch_add(1, std::memory_order_relaxed);
      break;
    }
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

void async_scheduler::apply_entry(ingress_entry &e, bool &counted_out) {
  // Stage 3: an entry applied keeps no owner of its message in the batch, so a move applied later
  // in the same drain walks its receiver's frame as the only holder (S3-Q2's counts).
  if (posted_message *m = std::get_if<posted_message>(&e)) {
    const value_t msg = std::move(m->value);
    // A host's message for a key homed here (or '#'), copied as a program's would be.
    if (!drop_forged(m->key))
      deliver_home(m->key, msg, /*uncapped=*/false, /*tee=*/true);
  } else if (posted_control *c = std::get_if<posted_control>(&e)) {
    apply_control(c->pid, c->cmd, counted_out);
  } else if (posted_process_box *pp = std::get_if<posted_process_box>(&e)) {
    apply_process(*pp); // Stage 3: a spawn or an adopt
  } else {
    detail::route_entry &r = std::get<detail::route_entry>(e);
    apply_route(r);
    r.value = value_t{}; // applied (a throw keeps it: entry_threw reads it)
  }
}

void async_scheduler::entry_threw(ingress_entry &e, bool counted_out) noexcept {
  if (posted_process_box *pp = std::get_if<posted_process_box>(&e)) {
    process_threw(*pp); // never dropped: an adopt killed, a spawn refused, counted there
    return;
  }
  if (posted_control *c = std::get_if<posted_control>(&e)) {
    // A command that threw is refused, unless its call returned (its done was called already).
    if (!counted_out) {
      controls_waiting_.fetch_sub(1, std::memory_order_release);
      refuse_control(c->cmd);
      ingress_counts_.control_refused.fetch_add(1, std::memory_order_relaxed);
    }
  } else if (detail::route_entry *r = std::get_if<detail::route_entry>(&e);
             r && r->what == detail::route_entry::kind::deliver) {
    if (!deliver_patched_) {
      // A deliver that threw before patching its frame (the throw rule, exec_router.h): stale, as
      // one would be, and its process, which still waits with that seq, subscribes again.
      deliver_threw(std::move(*r));
    } else if (r->broadcast != 0) {
      // Delivered, then threw: a tracked copy still answers taken, or its tracker would wait for
      // good (S2b.R2, C-m3).
      try {
        detail::route_entry t;
        t.what = detail::route_entry::kind::taken;
        t.key = r->key;
        t.broadcast = r->broadcast;
        post_routed(r->from, std::move(t));
      } catch (...) {
      }
    }
  }
  ingress_counts_.throw_dropped.fetch_add(1, std::memory_order_relaxed);
}

void async_scheduler::refuse_entry(ingress_entry &e) noexcept {
  if (posted_control *c = std::get_if<posted_control>(&e)) {
    controls_waiting_.fetch_sub(1, std::memory_order_release);
    refuse_control(c->cmd);
    ingress_counts_.control_refused.fetch_add(1, std::memory_order_relaxed);
  } else if (detail::route_entry *r = std::get_if<detail::route_entry>(&e)) {
    bounce_route(std::move(*r)); // to its home, or dropped and counted
  } else if (posted_process_box *pp = std::get_if<posted_process_box>(&e)) {
    refuse_process(*pp); // never dropped: a spawn refused, an adopt killed
  } else {
    ingress_counts_.destroy_dropped.fetch_add(1, std::memory_order_relaxed);
  }
}

bool async_scheduler::requeue_ingress(std::vector<ingress_entry> &batch, std::size_t m,
                                      std::vector<std::shared_ptr<async_call>> &finished,
                                      std::size_t f, bool for_move) noexcept {
  // The entry that threw is not put back: a delivery or a finish may have half happened, and the
  // command was refused.
  try {
    std::size_t capped = 0; // what goes back counts against the cap again
    for (std::size_t i = m; i < batch.size(); ++i) {
      if (std::holds_alternative<posted_message>(batch[i]))
        ++capped;
      else if (const auto *r = std::get_if<detail::route_entry>(&batch[i]))
        capped += r->what == detail::route_entry::kind::send && !r->uncapped ? 1 : 0;
    }
    std::lock_guard<std::mutex> lock(ingress_mutex_);
    ingress_pending_.store(true, std::memory_order_seq_cst); // the next drain looks again
    const std::size_t m0 = m;
    if (for_move) {
      // A move's split: room first, so nothing has moved if there is none (R3b).
      ingress_.reserve(ingress_.size() + (batch.size() - m));
      completions_.reserve(completions_.size() + (finished.size() - f));
    }
    // An insert that fails (no memory) leaves its queue as it was.
    ingress_.insert(ingress_.begin(), std::make_move_iterator(batch.begin() + m),
                    std::make_move_iterator(batch.end()));
    m = batch.size(); // back in the queue: its commands still waiting
    ingress_capped_ += capped;
    completions_.insert(completions_.begin(), std::make_move_iterator(finished.begin() + f),
                        std::make_move_iterator(finished.end()));
    if (for_move) { // what its drain takes again (skeptic1 N-1)
      requeued_ = batch.size() - m0;
      requeued_calls_ = finished.size() - f;
    }
    f = finished.size();
    return true;
  } catch (...) {
    if (for_move)
      return false; // only the reserves threw: nothing moved, the caller applies them in place
    // No memory to queue them again. A settled call left behind still wakes who waits for it: the
    // waiter's outcome() finishes the call. The commands left are refused rather than lost; the
    // messages and router entries left are counted.
    for (; f < finished.size(); ++f) {
      try {
        wake_async_waiters(finished[f]->channel());
      } catch (...) {
      }
    }
    for (; m < batch.size(); ++m) {
      if (posted_control *c = std::get_if<posted_control>(&batch[m])) {
        controls_waiting_.fetch_sub(1, std::memory_order_release);
        refuse_control(c->cmd);
        ingress_counts_.control_refused.fetch_add(1, std::memory_order_relaxed);
      } else if (posted_process_box *pp = std::get_if<posted_process_box>(&batch[m])) {
        refuse_process(*pp); // never dropped
      } else {
        ingress_counts_.throw_dropped.fetch_add(1, std::memory_order_relaxed);
      }
    }
  }
  return false;
}

bool async_scheduler::set_max_steps(int pid, uint64_t max_steps) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_steps = max_steps;
  return true;
}

bool async_scheduler::set_max_time(int pid, double seconds) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_time = seconds;
  return true;
}

bool async_scheduler::set_max_memory(int pid, uint64_t bytes) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_memory = bytes;
  return true;
}

bool async_scheduler::set_max_messages(int pid, uint64_t count) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_messages = count;
  return true;
}

bool async_scheduler::set_max_message_bytes(int pid, uint64_t bytes) {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  it->second->max_message_bytes = bytes;
  return true;
}

// ---------------------------------------------------------------------------
// Process info / query (same as sync)
// ---------------------------------------------------------------------------

process_info async_scheduler::make_info(const process &proc) const {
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

std::vector<process_info> async_scheduler::list_processes() const {
  std::vector<process_info> result;
  result.reserve(procs_.size());
  for (const auto &[pid, proc] : procs_.all()) {
    result.push_back(make_info(*proc));
  }
  std::sort(result.begin(), result.end(),
            [](const process_info &a, const process_info &b) { return a.pid < b.pid; });
  return result;
}

std::optional<process_info> async_scheduler::get_process_info(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  return make_info(*it->second);
}

std::optional<value_t> async_scheduler::get_result(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  if (it->second->status != process_status::terminated)
    return std::nullopt;
  return it->second->exit_code;
}

std::optional<std::string> async_scheduler::get_exit_error(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  return it->second->exit_error;
}

std::optional<value_t> async_scheduler::get_exit_exception(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return std::nullopt;
  return it->second->exit_exception;
}

void async_scheduler::raise_exit_exception(int pid) const {
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end() || !it->second->exit_exception)
    return;
  throw dsl_exception(*it->second->exit_exception, it->second->exit_original);
}

bool async_scheduler::reap(int pid, process_ptr *released) {
  verify_pump_owner(*this, "async_scheduler::reap");
  auto it = procs_.all().find(pid);
  if (it == procs_.all().end())
    return false;
  const process_status st = it->second->status;
  if (!is_finished(st))
    return false; // never drop a still-live (ready/running/waiting/paused) process
  // Held across the cancel, whose rate read may publish to the tree: its slots may change the
  // process table (reap this process, add others), so `it` is not read after it.
  process_ptr proc = it->second;
  cancel_async_calls(pid);
  // Its env, state, watch_handlers and captured values (including any Python holders) all live on
  // the process object, so erasing it frees them, or `released` takes them to free later. The
  // process stepping now (its on_complete reaping it) is erased once its step is over.
  if (!remote_waits_.empty())
    end_remote_wait(pid); // a wait no kill ended (S2b.4)
  drop_arriving(pid);     // Stage 3: reaped before a publish had it (R3-mid S-3)
  if (pid == current_pid_) {
    reap_after_step_ = pid;
  } else {
    procs_.erase(pid);
    if (router_) // the directory: from its creation until its reap (exec_router.h)
      router_->directory().remove(pid);
    if (released)
      *released = std::move(proc);
  }
  return true;
}

std::unordered_map<int, value_t> async_scheduler::get_results() const {
  std::unordered_map<int, value_t> results;
  for (const auto &[pid, proc] : procs_.all()) {
    if (proc->status == process_status::terminated) {
      results[pid] = proc->exit_code;
    }
  }
  return results;
}

scheduler_stats async_scheduler::get_stats() const {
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

// ---------------------------------------------------------------------------
// Stage 3: posted processes and moves (S3a; async_scheduler.h's rules). Until something posts a
// process or a move (S3b), none of it runs.
// ---------------------------------------------------------------------------

namespace {

// posted_process::placed, once (taken first); one that throws is ignored.
void call_placed(posted_process &pp, int pid, bool created) noexcept {
  if (!pp.placed)
    return;
  try {
    const std::function<void(int, bool)> fn = std::move(pp.placed);
    pp.placed = nullptr;
    fn(pid, created);
  } catch (...) {
  }
}

// The owner's gate the poster entered, left once.
void leave_gate(posted_process &pp) noexcept {
  if (pp.gate) {
    pp.gate->leave();
    pp.gate.reset();
  }
}

// The message of the exception being handled, for a spawn entry that threw ("internal error" for
// one that is no std::exception).
std::string current_what() noexcept {
  try {
    if (const std::exception_ptr e = std::current_exception())
      std::rethrow_exception(e);
  } catch (const std::exception &x) {
    try {
      return x.what();
    } catch (...) {
    }
  } catch (...) {
  }
  return "internal error";
}

} // namespace

std::string to_string(move_refusal r) {
  switch (r) {
  case move_refusal::none:
    return "none";
  case move_refusal::unknown:
    return "unknown";
  case move_refusal::not_ready:
    return "not ready";
  case move_refusal::current:
    return "current";
  case move_refusal::reap_marked:
    return "reap marked";
  case move_refusal::data_work:
    return "data work";
  case move_refusal::reading:
    return "reading";
  case move_refusal::async_call:
    return "async call";
  case move_refusal::watches:
    return "watches";
  case move_refusal::fork_family:
    return "fork family";
  case move_refusal::lock_wait:
    return "lock wait";
  case move_refusal::holder:
    return "holder";
  case move_refusal::on_complete:
    return "on_complete";
  case move_refusal::not_movable:
    return "not movable";
  case move_refusal::shared_account:
    return "shared account";
  case move_refusal::other_manager:
    return "other manager";
  case move_refusal::owner_closing:
    return "owner closing";
  case move_refusal::shared:
    return "shared";
  case move_refusal::target_closed:
    return "target closed";
  case move_refusal::unwritable:
    return "unwritable";
  case move_refusal::channel_flow:
    return "channel flow";
  case move_refusal::os_process:
    return "os process";
  }
  return "unknown refusal";
}

bool async_scheduler::post_process(std::unique_ptr<posted_process> &&pp) {
  // Any thread. A refused entry stays in `pp`, so its poster can keep it (spawn-isolated tries the
  // next group with it). A move's detach posts through post_adopt, which also takes S3c's rekey.
  return pp && push_process(pp);
}

bool async_scheduler::push_process(posted_process_box &pp) {
  // Under the ingress mutex: open (not routed out, not being destroyed), room for the entry, then
  // the entry's under_lock, then the push, so a control posted once under_lock ran queues behind
  // it. Never capped; notified under the lock, as post_control is.
  std::lock_guard<std::mutex> lock(ingress_mutex_);
  if (destroying_ || routed_out_)
    return false;
  if (ingress_.size() == ingress_.capacity()) // the push can't fail once under_lock ran
    ingress_.reserve(std::max<std::size_t>(16, 2 * ingress_.capacity()));
  if (pp->under_lock)
    pp->under_lock();
  // Placement's load from now on (live_processes), a spawn's or an adopt's (R3b-1).
  live_count_.fetch_add(1, std::memory_order_relaxed);
  ingress_.emplace_back(std::in_place_type<posted_process_box>, std::move(pp));
  ingress_pending_.store(true, std::memory_order_seq_cst);
  notify_work();
  return true;
}

std::size_t async_scheduler::live_processes() const noexcept {
  return live_count_.load(std::memory_order_relaxed);
}

move_refusal async_scheduler::can_move(int pid) const {
  // The single checks (S3-Q7), the first refusal winning; the target's check_target is the
  // detach's. Current before not_ready: the process being stepped is running, so check_status
  // alone would hide what makes it so.
  const process *const p = procs_.find(pid);
  if (!p)
    return move_refusal::unknown;
  move_refusal r = check_not_current(*p);
  if (r == move_refusal::none)
    r = check_status(*p);
  if (r == move_refusal::none)
    r = check_data_work(*p);
  if (r == move_refusal::none)
    r = check_async_calls(*p);
  if (r == move_refusal::none && handles_.started_by(pid))
    r = move_refusal::os_process; // IO-9b
  if (r == move_refusal::none)
    r = check_watches(*p);
  if (r == move_refusal::none)
    r = check_fork_family(*p);
  if (r == move_refusal::none)
    r = check_locks(*p);
  if (r == move_refusal::none)
    r = check_on_complete(*p);
  if (r == move_refusal::none)
    r = check_movable(*p);
  if (r == move_refusal::none)
    r = check_account(*p);
  if (r == move_refusal::none)
    r = check_owner_gate(*p);
  return r;
}

move_refusal async_scheduler::check_status(const process &p) const noexcept {
  // A frozen process (MC.3a) waits for its thaw where it is.
  return p.status == process_status::ready && !p.table.frozen ? move_refusal::none
                                                              : move_refusal::not_ready;
}

move_refusal async_scheduler::check_not_current(const process &p) const noexcept {
  // The mark first: only the stepping process is ever marked (its own on_complete reaped it), so
  // tested after `current` it would never be named (R3-mid S-4).
  if (reap_after_step_ == p.pid)
    return move_refusal::reap_marked;
  return p.pid == current_pid_ || procs_.runner() == &p ? move_refusal::current
                                                        : move_refusal::none;
}

move_refusal async_scheduler::check_data_work(const process &p) const noexcept {
  // Any deep-data work, a heap measurement included (S3a.0a): dropped and measured again at the
  // target, it would add data steps an unmoved run doesn't take (S3.md 8). A forced move retries.
  if (p.state.data_work)
    return move_refusal::data_work;
  return p.state.reading ? move_refusal::reading : move_refusal::none;
}

move_refusal async_scheduler::check_async_calls(const process &p) const noexcept {
  // Calls in flight, found by a scan (process::async_calls counts calls made): moves are rare.
  for (const std::shared_ptr<async_call> &call : async_calls_)
    if (call->pid() == p.pid)
      return move_refusal::async_call;
  return move_refusal::none;
}

move_refusal async_scheduler::check_watches(const process &p) const noexcept {
  return !p.watch_handlers.empty() || !p.pending_watch_events.empty() || p.in_watch_handler
             ? move_refusal::watches
             : move_refusal::none;
}

move_refusal async_scheduler::check_fork_family(const process &p) const noexcept {
  // A live process here sharing its context (keep_alive), or one it forked or was forked from
  // with the same one (none included): they share frames. A spawned child has a context of its
  // own, so it is no family.
  for (const auto &[pid, qp] : procs_.all()) {
    const process &q = *qp;
    if (&q == &p || is_finished(q.status) || q.keep_alive != p.keep_alive)
      continue;
    if (p.keep_alive || q.parent_pid == p.pid || p.parent_pid == q.pid)
      return move_refusal::fork_family;
  }
  return move_refusal::none;
}

move_refusal async_scheduler::check_locks(const process &p) const noexcept {
  if (p.lock_waiting || (p.locks && p.locks->ticket) || p.lock_expired_pending)
    return move_refusal::lock_wait;
  if (detail::lock_home::holds_locks(p) && !(home_ && home_->moves_holders()))
    return move_refusal::holder; // until S3c (S3-Q8)
  return move_refusal::none;
}

move_refusal async_scheduler::check_on_complete(const process &p) const noexcept {
  return p.on_complete ? move_refusal::on_complete : move_refusal::none;
}

move_refusal async_scheduler::check_movable(const process &p) const noexcept {
  return p.rebind ? move_refusal::none : move_refusal::not_movable;
}

move_refusal async_scheduler::check_account(const process &p) const noexcept {
  // Another live process here charging the same frame account (a spawn copies its parent's):
  // moved, the two would charge it from two threads.
  if (!p.account)
    return move_refusal::none;
  for (const auto &[pid, qp] : procs_.all())
    if (qp.get() != &p && !is_finished(qp->status) && qp->account == p.account)
      return move_refusal::shared_account;
  return move_refusal::none;
}

move_refusal async_scheduler::check_owner_gate(const process &p) const {
  // Its owner's gate closing (pool.kill_owner, S3-Q10); none without a router or an owner.
  if (!router_ || p.owner.empty())
    return move_refusal::none;
  return router_->owner_gate(p.owner)->closing() ? move_refusal::owner_closing : move_refusal::none;
}

move_refusal async_scheduler::check_target(const async_scheduler &to) const noexcept {
  // The managers compared without building one (locks() builds a private one lazily): a
  // scheduler with no home yet has a private manager to come, its own. An app's groups and group
  // 0 attach the app's as they are made.
  detail::lock_home *const mine = home_.get();
  detail::lock_home *const theirs = to.home_.get();
  return mine && theirs && &mine->manager() == &theirs->manager() ? move_refusal::none
                                                                  : move_refusal::other_manager;
}

async_scheduler::move_stats async_scheduler::move_counters() const noexcept {
  move_stats m;
  m.moves = move_counts_.moves.load(std::memory_order_relaxed);
  m.moves_refused = move_counts_.moves_refused.load(std::memory_order_relaxed);
  m.adopted = move_counts_.adopted.load(std::memory_order_relaxed);
  m.adopt_killed = move_counts_.adopt_killed.load(std::memory_order_relaxed);
  m.spawned = move_counts_.spawned.load(std::memory_order_relaxed);
  m.spawn_refused = move_counts_.spawn_refused.load(std::memory_order_relaxed);
  m.forwarded = move_counts_.forwarded.load(std::memory_order_relaxed);
  return m;
}

void async_scheduler::movable_processes(std::vector<const process *> &out) const {
  out.clear();
  for (const auto &entry : procs_.all())
    if (const process *p = entry.second.get(); p && p->rebind && !is_finished(p->status))
      out.push_back(p);
}

void async_scheduler::apply_process(posted_process_box &pp) {
  // Routed out (leave_router's step 2d kept it for the destructor): a teardown's kills may have
  // run already, so it is refused now as the destructor would refuse it.
  if (routed_out_) {
    refuse_process(pp);
    return;
  }
  if (pp->what == posted_process::kind::spawn)
    apply_spawn(*pp);
  else
    adopt(*pp);
}

void async_scheduler::apply_spawn(posted_process &pp) {
  // A spawn entry (S3-Q4): the child with the pid its poster drew, which wrote its directory entry
  // too, made as execute makes one, at its pid's place in the run queue.
  if (pp.gate && pp.gate->closing()) {
    refuse_spawn(pp, "owner_reaped"); // pool.kill_owner's rounds are on (S3-Q10)
    return;
  }
  // A child that can't be made (its script doesn't parse) is the poster's error, not this group's
  // (R3-mid D-1): refused, its placed and on_end telling the poster, and the drain goes on. No
  // memory keeps the throw rule (process_threw).
  const submit_settings *set = nullptr;
  process_ptr child;
  try {
    child = make_submitted(pp.pid, pp.opts, set);
    child->state = evaluator_.create_state(pp.script, pp.opts.env, set->parse);
  } catch (const std::bad_alloc &) {
    throw;
  } catch (const std::exception &e) {
    refuse_spawn(pp, e.what());
    return;
  } catch (...) {
    refuse_spawn(pp, "internal error");
    return;
  }
  process &proc = *child;
  proc.state.data_step_nodes = set->data_step_nodes;
  proc.state.stats.start();
  // The entry keeps nothing the child holds (R3-mid C-1), so neither the walk below nor a move in
  // this drain counts it as an owner: only what a refusal reads stays (its name, owner, parent and
  // on_end, the last until the child is in the table).
  {
    execute_options kept;
    kept.name = std::move(pp.opts.name);
    kept.owner = std::move(pp.opts.owner);
    kept.parent_pid = pp.opts.parent_pid;
    kept.on_end = std::move(pp.opts.on_end);
    pp.opts = std::move(kept);
    std::string().swap(pp.script);
  }
  // CVC_EXEC_VERIFY (S3-Q15): a movable child is isolated as it is made.
  if (proc.rebind && verifies_pump_owner()) {
    const process *const members[] = {&proc};
    const isolation_report r = check_isolated(members);
    if (!r) {
      std::fprintf(stderr, "spawn entry: movable child %d is not isolated: %s\n", proc.pid,
                   r.message().c_str());
      std::abort();
    }
  }
  procs_.insert_ordered(child, &rr_index_); // live already: counted at the post
  pp.opts.on_end = nullptr;                 // the child's alone now
  move_counts_.spawned.fetch_add(1, std::memory_order_relaxed);
  call_placed(pp, pp.pid, true);
  leave_gate(pp);
}

void async_scheduler::refuse_spawn(posted_process &pp, const std::string &reason) noexcept {
  if (router_)
    router_->directory().remove(pp.pid); // the poster wrote it
  live_count_.fetch_sub(1, std::memory_order_relaxed);
  if (pp.opts.on_end) {
    // The end hook hears of a child that never ran: a stand-in, ended killed with `reason`.
    try {
      process stand_in;
      stand_in.pid = pp.pid;
      stand_in.name = pp.opts.name.empty() ? "proc-" + std::to_string(pp.pid) : pp.opts.name;
      stand_in.owner = pp.opts.owner;
      stand_in.parent_pid = pp.opts.parent_pid;
      stand_in.status = process_status::killed;
      stand_in.exit_error = reason;
      stand_in.on_end = std::move(pp.opts.on_end);
      run_on_end(stand_in);
    } catch (...) {
    }
  }
  move_counts_.spawn_refused.fetch_add(1, std::memory_order_relaxed);
  call_placed(pp, pp.pid, false);
  leave_gate(pp);
}

void async_scheduler::adopt(posted_process &pp) {
  // A move's adopt (S3-Q7), in this scheduler's drain. Nothing is charged: no step.
  const process_ptr p = pp.p; // held across: a throw before the insert leaves it in the entry
  process &proc = *p;
  const int pid = proc.pid;
  pp.pid = pid;
  cycle_registry &registry = *evaluator_.context().registry;
  // The allocating steps first: room for its account's note (the insert makes room for itself).
  if (proc.account && accounts_.size() == accounts_.capacity())
    accounts_.reserve(std::max<std::size_t>(4, 2 * accounts_.capacity()));
  const bool closing = pp.gate && pp.gate->closing();
  proc.inherited_priority = INT_MAX; // before the insert: its level is its own priority's
  procs_.insert_ordered(p, &rr_index_);
  pp.p.reset(); // in the table: a throw from here on kills it there (process_threw)
  adopt_account(proc, proc.account); // counted live at its post (R3b-1)
  retrack(registry, std::move(pp.tracking));
  if (closing) {
    // Its owner's gate closed meanwhile (pool.kill_owner): killed here as kill kills it (on_end
    // included). Its directory entry, which names this group since the post, goes at its reap.
    kill_process(proc, "owner_reaped");
    move_counts_.adopt_killed.fetch_add(1, std::memory_order_relaxed);
    call_placed(pp, pid, false);
    leave_gate(pp);
    return;
  }
  if (pp.to && proc.rebind)
    proc.rebind(*pp.to); // its context follows it (S3-Q5)
  // A holder in a priority home (S3c; dead while lock_home::moves_holders() is false): the
  // inherited priority its rekeyed record has here (protocol 9).
  if (home_ && home_->applies_priorities() && detail::lock_home::holds_locks(proc))
    home_->apply_post(detail::lock_post{detail::lock_post::kind::relevel, pid, 0});
  move_counts_.adopted.fetch_add(1, std::memory_order_relaxed);
  call_placed(pp, pid, true);
  leave_gate(pp);
}

void async_scheduler::process_threw(posted_process_box &box) noexcept {
  // The throw rule for a posted process: never dropped.
  posted_process &pp = *box;
  if (process *const p = procs_.find(pp.pid); p && !pp.p) {
    // In the table (an adopt whose rebind threw, say): killed there as kill kills it, unless it
    // ended already (a kill that threw has still killed it).
    if (!is_finished(p->status)) {
      try {
        kill_process(*p, "internal error");
      } catch (...) {
      }
    }
    (pp.what == posted_process::kind::spawn ? move_counts_.spawn_refused
                                            : move_counts_.adopt_killed)
        .fetch_add(1, std::memory_order_relaxed);
    call_placed(pp, pp.pid, false);
    leave_gate(pp);
  } else if (pp.what == posted_process::kind::spawn) {
    refuse_spawn(pp, current_what()); // never made: its script's error, say
  } else if (pp.p) {
    kill_unadopted(pp, "internal error");
  }
}

void async_scheduler::refuse_process(posted_process_box &box) noexcept {
  // The destructor's (the target destroyed with it queued: as its own processes, killed by the
  // teardown), a routed-out apply's, and requeue_ingress's with no memory.
  if (!box)
    return;
  posted_process &pp = *box;
  const char *const reason = destroying_ || routed_out_ ? "killed_by_user" : "internal error";
  if (pp.what == posted_process::kind::spawn)
    refuse_spawn(pp, reason);
  else if (pp.p)
    kill_unadopted(pp, reason);
}

void async_scheduler::kill_unadopted(posted_process &pp, const char *reason) noexcept {
  const int pid = pp.p->pid;
  end_untabled(*pp.p, std::move(pp.tracking), reason);
  live_count_.fetch_sub(1, std::memory_order_relaxed); // counted at its post (R3b-1)
  drop_arriving(pid);                                  // its in-flight row (R3-mid S-3)
  move_counts_.adopt_killed.fetch_add(1, std::memory_order_relaxed);
  call_placed(pp, pid, false);
  leave_gate(pp);
}

void async_scheduler::end_untabled(process &p, moved_tracking &&tracking,
                                   const char *reason) noexcept {
  const int pid = p.pid;
  // Its objects tracked here, so this registry collects what it leaked (its deleter, at the
  // latest).
  cycle_registry *registry = nullptr;
  try {
    registry = evaluator_.context().registry;
    retrack(*registry, std::move(tracking));
  } catch (...) {
  }
  // Its lock mirror: a record rekeyed to this home (S3c) ends here with abandon; once the home is
  // gone (the destructor), its detach_home has ended it.
  if (p.locks && home_) {
    try {
      home_->process_ended(p, true);
    } catch (...) {
    }
  }
  if (p.locks) {
    p.locks->holds.clear();
    p.locks->ticket.reset();
  }
  p.lock_waiting = false;
  p.lock_deadline.reset();
  p.lock_expired_pending = false;
  p.inherited_priority = INT_MAX;
  p.status = process_status::killed;
  try {
    p.exit_error = reason;
  } catch (...) {
  }
  p.state.stats.mark_complete();
  if (router_)
    router_->directory().remove(pid); // it names this group
  if (p.on_end)
    run_on_end(p);
  if (registry) {
    try {
      note_process_exit(*registry);
    } catch (...) {
    }
  }
}

bool async_scheduler::apply_move(int pid, const move_order &order) {
  // The move control (S3-Q7), applied in this scheduler's drain: no process current, no run open,
  // its token held. The order names a group by its handle, which is not this one.
  if (!order.to || order.to != order.to_handle.group() ||
      (route_self_ && order.to_handle == route_self_)) {
    move_counts_.moves_refused.fetch_add(1, std::memory_order_relaxed);
    return false;
  }
  // Pid -1: each movable ready process, in pid order, the pids taken first.
  std::vector<int> pids;
  if (pid >= 0) {
    pids.push_back(pid);
  } else {
    for (const auto &[q, p] : procs_.all())
      if (p->rebind && p->status == process_status::ready)
        pids.push_back(q);
    std::sort(pids.begin(), pids.end());
  }
  bool moved = false;
  for (const int q : pids) {
    if (detach(q, order) == move_refusal::none)
      moved = true;
    else
      move_counts_.moves_refused.fetch_add(1, std::memory_order_relaxed);
  }
  return moved;
}

move_refusal async_scheduler::detach(int pid, const move_order &order) {
  // A move's detach, in the order the rules above the class give (S3-Q7, as S3a.0a amends it: no
  // heap measurement is in flight, check_data_work refused one). Until the post, a refusal leaves
  // the process here as it was.
  process *const found = procs_.find(pid);
  if (!found)
    return move_refusal::unknown;
  process &p = *found;
  if (const move_refusal r = can_move(pid); r != move_refusal::none)
    return r;
  // The target, read under its handle's lock while it is open: a group of this app's routing,
  // not this scheduler, with this scheduler's lock manager.
  move_refusal target = move_refusal::target_closed;
  order.to_handle.visit([&](async_scheduler &t) {
    if (&t != this && router_ && t.router_ == router_)
      target = check_target(t);
  });
  if (target != move_refusal::none)
    return target;
  // The walk (S3-Q2): counts mode, with a census. Refused as shared, it collects this registry
  // once when anything was tracked since its last collection (a leaked cycle into the process),
  // and walks again.
  cycle_registry &registry = *evaluator_.context().registry;
  const process *const members[] = {&p};
  isolation_options walk;
  walk.how = isolation_options::mode::counts;
  walk.max_nodes = order.max_nodes;
  isolation_census census;
  isolation_report verdict = check_isolated(members, walk, &census);
  if (verdict.what == isolation_report::verdict::shared &&
      tracked_since_collection(registry) != 0) {
    collect_cycles(registry);
    census = isolation_census();
    verdict = check_isolated(members, walk, &census);
  }
  if (!verdict)
    return move_refusal::shared;
  // What the post needs, made before the process leaves the table: its gate, the entry, the
  // directory's move to run under the target's ingress mutex, and its row for the target's info
  // until the target publishes one (R3-mid S-3).
  std::shared_ptr<detail::owner_gate> gate;
  if (!p.owner.empty())
    gate = router_->owner_gate(p.owner);
  auto box = std::make_unique<posted_process>();
  box->what = posted_process::kind::adopt;
  box->pid = pid;
  box->to = order.to;
  box->placed = order.on_adopt;
  box->under_lock = [dir = &router_->directory(), pid, to = order.to_handle] {
    dir->move(pid, to);
  };
  published_process row = make_row(p, clock::now());
  // A stale remote wait ends with its unsubscribe (a ready process may keep one).
  if (!remote_waits_.empty())
    end_remote_wait(pid);
  // Out of the table, and its account out of this scheduler's (AD-9: check_account found no other
  // live process here with it, so this frame reset no longer touches it).
  box->p = procs_.detach(pid);
  process &moving = *box->p;
  if (moving.account)
    std::erase_if(accounts_, [&](const std::weak_ptr<frame_account> &w) {
      return !w.owner_before(moving.account) && !moving.account.owner_before(w);
    });
  // Back here untouched, as it was: refused by the gate or the target, or a throw. At its place,
  // the round-robin index left as the detach left it, so the next pick is as it was (R3-mid S-2).
  // With no room even for that, it ends here as an adopt no one could take ends (R3-mid C-4):
  // never dropped. Its account and tracking come back after it, best effort.
  const auto put_back = [&]() noexcept {
    bool in = false;
    try {
      procs_.insert_ordered(box->p);
      in = true;
    } catch (...) {
    }
    if (!in) {
      const int ended = moving.pid;
      end_untabled(moving, std::move(box->tracking), "internal error");
      drop_arriving(ended); // a row handed here by its last move (skeptic1 N-3)
      live_count_.fetch_sub(1, std::memory_order_relaxed);
      return;
    }
    try {
      adopt_account(moving, moving.account);
    } catch (...) {
    }
    try {
      retrack(registry, std::move(box->tracking));
    } catch (...) {
    }
  };
  bool posted = false;
  try {
    box->tracking = take_tracking(registry, census);
    if (gate && !gate->enter()) {
      put_back();
      return move_refusal::owner_closing;
    }
    box->gate = gate;
    // A holder's record is rekeyed in the post too (S3c; dead while moves_holders() is false,
    // since check_locks refuses holders).
    detail::lock_home *const rekey_from =
        detail::lock_home::holds_locks(moving) ? home_.get() : nullptr;
    order.to_handle.visit(
        [&](async_scheduler &t) { posted = post_adopt(t, box, rekey_from, order.to_handle, row); });
  } catch (...) {
    if (box && box->gate)
      box->gate->leave();
    if (box)
      put_back();
    throw;
  }
  if (!posted) {
    // Closed meanwhile (routed out, destroying, or its handle closed): nothing ran there.
    if (box->gate)
      box->gate->leave();
    put_back();
    return move_refusal::target_closed;
  }
  return move_refusal::none; // its counts and moved-to entry are post_adopt's
}

bool async_scheduler::post_adopt(async_scheduler &t, posted_process_box &box,
                                 detail::lock_home *rekey_from, const group_ref &to,
                                 published_process &row) {
  // The detach's post (S3-Q7 step 7, R3-mid C-2): this scheduler's ingress mutex and the
  // target's, the only place two ingress mutexes nest (std::scoped_lock takes them deadlock-free:
  // two groups may move processes to each other at once). Then the target's pub_mu_, the
  // source's (each alone) and a
  // directory shard, leaves.
  const int pid = box->pid;
  std::scoped_lock lock(ingress_mutex_, t.ingress_mutex_);
  if (t.destroying_ || t.routed_out_)
    return false;
  // This scheduler's queued commands for the pid go with it, behind the adopt, in their order: one
  // poster's commands for one pid keep it across the move. What can fail comes first (room for
  // them there, the moved-to entry, the target's row), so nothing fails once the push began.
  std::size_t taken = 0;
  if (carry_commands_) // not after a split that could not put its batch back (R3-N1)
    for (const ingress_entry &e : ingress_)
      if (const posted_control *c = std::get_if<posted_control>(&e);
          c && c->pid == pid && follows_pid(c->cmd.what))
        ++taken;
  if (t.ingress_.capacity() - t.ingress_.size() < taken + 1)
    t.ingress_.reserve(std::max(t.ingress_.size() + taken + 1, 2 * t.ingress_.capacity()));
  try {
    note_moved(pid, to); // posters read it under this mutex from now on
    std::lock_guard<std::mutex> pub(t.pub_mu_);
    t.pub_arriving_.insert_or_assign(pid, std::move(row));
    t.pub_arriving_count_.store(t.pub_arriving_.size(), std::memory_order_relaxed);
  } catch (...) {
    forget_moved(pid);
    throw;
  }
  // S3c: a holder's record rekeyed to the target's home (dead while moves_holders() is false).
  if (rekey_from && (!t.home_ || !rekey_from->rekey_for_move(*box->p, *t.home_))) {
    forget_moved(pid);
    t.drop_arriving(pid);
    return false;
  }
  t.forget_moved(pid); // back there: it forwards nothing for the pid any more
  drop_arriving(pid);  // moving on before this scheduler published it
  box->under_lock();   // the directory names the target from here on
  t.ingress_.emplace_back(std::in_place_type<posted_process_box>, std::move(box));
  auto kept = ingress_.begin();
  std::size_t index = 0, from_split = 0; // from the front a move's split put back (requeued_)
  for (auto it = ingress_.begin(); it != ingress_.end(); ++it, ++index) {
    const posted_control *c = std::get_if<posted_control>(&*it);
    if (taken != 0 && c && c->pid == pid && follows_pid(c->cmd.what)) {
      t.ingress_.push_back(std::move(*it));
      from_split += index < requeued_ ? 1 : 0;
    } else {
      if (kept != it)
        *kept = std::move(*it);
      ++kept;
    }
  }
  ingress_.erase(kept, ingress_.end());
  requeued_ -= from_split;
  if (taken != 0) { // their waiting counts move with them
    t.controls_waiting_.fetch_add(taken, std::memory_order_release);
    controls_waiting_.fetch_sub(taken, std::memory_order_release);
  }
  // The source's counts with the post, and the target's, so the process is counted in exactly
  // one group at every moment (R3-mid C-5, R3b-1).
  live_count_.fetch_sub(1, std::memory_order_relaxed);
  t.live_count_.fetch_add(1, std::memory_order_relaxed);
  move_counts_.moves.fetch_add(1, std::memory_order_relaxed);
  t.ingress_pending_.store(true, std::memory_order_seq_cst);
  t.notify_work();
  return true;
}

void async_scheduler::forward_control(int pid, control_cmd &cmd, group_ref to, bool &counted_out) {
  // Its done goes with it (post_on). It stops counting here only once the target counted it
  // (R3-mid C-6), so has_pending_control() is never false at both ends meanwhile.
  bool posted = false;
  try {
    posted = post_on(to, pid, std::move(cmd));
  } catch (...) {
    controls_waiting_.fetch_sub(1, std::memory_order_release);
    counted_out = true;
    ingress_counts_.control_refused.fetch_add(1, std::memory_order_relaxed);
    throw;
  }
  controls_waiting_.fetch_sub(1, std::memory_order_release);
  counted_out = true;
  move_counts_.forwarded.fetch_add(1, std::memory_order_relaxed); // sent on, as at a post
  if (!posted)
    ingress_counts_.control_refused.fetch_add(1, std::memory_order_relaxed);
}

void async_scheduler::note_moved(int pid, const group_ref &to) {
  // Under ingress_mutex_. The last 4096 moved pids (S3-Q7): an older poster's control is refused
  // as an unknown pid.
  if (moved_to_.insert_or_assign(pid, to).second)
    moved_order_.push_back(pid);
  while (moved_order_.size() > 4096) {
    moved_to_.erase(moved_order_.front());
    moved_order_.pop_front();
  }
  moved_count_.store(moved_to_.size(), std::memory_order_relaxed);
}

void async_scheduler::forget_moved(int pid) noexcept {
  // Under ingress_mutex_.
  if (moved_to_.empty() || moved_to_.erase(pid) == 0)
    return;
  const auto it = std::find(moved_order_.begin(), moved_order_.end(), pid);
  if (it != moved_order_.end())
    moved_order_.erase(it);
  moved_count_.store(moved_to_.size(), std::memory_order_relaxed);
}

group_ref async_scheduler::moved_to(int pid) {
  std::lock_guard<std::mutex> lock(ingress_mutex_);
  const auto it = moved_to_.find(pid);
  return it == moved_to_.end() ? group_ref() : it->second;
}

} // namespace cvc::state_exec

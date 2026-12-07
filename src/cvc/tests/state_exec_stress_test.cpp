// Threaded execution, Stage 2b (docs/STATE_EXEC_THREADED.md 8.8; S2.md 4): ST-1 and ST-2, a random
// program generator over 16 groups of one app (messages across groups, broadcasts, timed receives,
// kills and pauses within and across groups, group churn), checked for no loss, no duplicate, no
// hang and no crash. The CTest form is short (seconds in Release; smaller in Debug and under a
// sanitizer). The nightly lane's long forms: CVC_EXEC_STRESS_MINUTES=<m> runs ST-1's seeds for m
// minutes; CVC_EXEC_STRESS_SEEDS=<n> runs ST-2 over n CVC_EXEC_FUZZ seeds. CVC_EXEC_STRESS_LOCAL=1
// checks the generator itself: every key's receivers in its home group and every sender sending
// only to its own group's keys, with no churn, so the run needs no router (it holds on S2b.0's
// stubs). No case name contains "Stress", so the PR lanes and the sanitizer legs (run.sh's
// -*Stress*) run the short form too.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/exec_pool.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exec_group.h>
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <functional>
#include <gtest/gtest.h>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <thread>
#include <vector>

using namespace cvc::state_exec;

namespace {

using st_clock = std::chrono::steady_clock;

constexpr double kStInf = std::numeric_limits<double>::infinity();
constexpr st_clock::time_point kStNoDeadline = st_clock::time_point::max();
constexpr std::uint64_t kStPump = 300;      // one pump's steps, both modes
constexpr std::uint64_t kStAlone = 20000;   // a churned group's own pumps
constexpr double kStProcessCeiling = 600.0; // a process's own backstop
// A run's ceiling (rule 7: a hang guard only, far above what a run takes).
constexpr double kStRunCeiling = 300.0;

#ifdef NDEBUG
constexpr bool kStDebug = false;
#else
constexpr bool kStDebug = true;
#endif

bool st_sanitizer() {
  const char *v = std::getenv("CVC_LOCKS_SANITIZER");
  return v && *v && std::string(v) != "0";
}

double st_since(st_clock::time_point t) {
  return std::chrono::duration<double>(st_clock::now() - t).count();
}

long st_env_number(const char *name, long fallback) {
  const char *v = std::getenv(name);
  if (!v || !*v)
    return fallback;
  char *end = nullptr;
  const long n = std::strtol(v, &end, 10);
  return end && *end == '\0' && n > 0 ? n : fallback;
}

// An environment variable set while it lives (CVC_EXEC_FUZZ, read when a pool or a scheduler is
// built), and restored after.
class st_env_var {
public:
  st_env_var(const char *name, const std::optional<std::string> &value) : name_(name) {
    if (const char *old = std::getenv(name))
      old_ = old;
    set(value ? value->c_str() : nullptr);
  }
  ~st_env_var() { set(old_ ? old_->c_str() : nullptr); }
  st_env_var(const st_env_var &) = delete;
  st_env_var &operator=(const st_env_var &) = delete;

private:
  void set(const char *value) {
#ifdef _WIN32
    _putenv_s(name_.c_str(), value ? value : "");
#else
    if (value)
      setenv(name_.c_str(), value, 1);
    else
      unsetenv(name_.c_str());
#endif
  }
  std::string name_;
  std::optional<std::string> old_;
};

// A run's size.
struct st_params {
  int groups;         // groups besides group 0
  int senders;        // sender processes per group at the start
  int messages;       // messages per sender
  int min_frames;     // host-loop passes at least, for the storms
  int churn_every;    // passes between two churns
  bool local = false; // CVC_EXEC_STRESS_LOCAL: every message in its home group, no churn
};

st_params st_default_params() {
  st_params p = st_sanitizer() ? st_params{6, 1, 8, 60, 25}
                : kStDebug     ? st_params{8, 1, 12, 120, 30}
                               : st_params{16, 2, 25, 600, 40};
  p.local = st_env_number("CVC_EXEC_STRESS_LOCAL", 0) == 1;
  return p;
}

// A scheduler of the run's app: group 0 or an exec_group (owner "stress", one prefix), with one
// environment (the intrinsics, unchrooted, plus the run's natives). Group 0's processes are killed
// and reaped when its node goes, before the environment; a group goes before its environment.
class st_node {
public:
  explicit st_node(cvc::app &app) : app_(app), sched_(&app.exec_scheduler()), name_("group 0") {
    init_env();
  }
  st_node(cvc::app &app, const std::string &name, const std::string &prefix)
      : app_(app), name_(name) {
    exec_group::options o;
    o.name = name;
    o.owner = "stress";
    o.app = &app;
    o.watch_root = &app.root();
    o.channel_prefixes = {prefix};
    group_ = std::make_unique<exec_group>(std::move(o));
    sched_ = &group_->sched();
    init_env();
  }
  st_node(const st_node &) = delete;
  st_node &operator=(const st_node &) = delete;
  ~st_node() {
    env_.reset();
    if (group_) {
      group_.reset();
      return;
    }
    try {
      async_scheduler::pump_owner_scope token(*sched_);
      for (const int pid : pids_) {
        sched_->kill(pid);
        sched_->reap(pid);
      }
    } catch (...) {
    }
  }

  async_scheduler &sched() { return *sched_; }
  exec_group *group() { return group_.get(); }
  const std::string &name() const { return name_; }
  environment_ptr env() { return env_; }

  int submit(const std::string &script) {
    execute_options o;
    o.env = environment::extend(env_);
    o.max_time = kStProcessCeiling;
    o.owner = "stress";
    const int pid = group_ ? group_->execute(script, o) : sched_->execute(script, o);
    pids_.push_back(pid);
    return pid;
  }
  std::uint64_t pump(std::uint64_t steps) {
    if (group_)
      return group_->pump({steps, kStInf}).steps;
    async_scheduler::pump_owner_scope token(*sched_);
    sched_->drain_ingress();
    sched_->wake_awaiting();
    return sched_->sync_run_steps(steps, std::nullopt);
  }
  bool busy() {
    if (group_)
      return group_->wants_pump();
    const scheduler_stats s = sched_->get_stats();
    return sched_->has_pending_ingress() || s.ready + s.running > 0;
  }
  std::optional<process_status> status(int pid) {
    const auto i = sched_->get_process_info(pid);
    return i ? std::optional<process_status>(i->status) : std::nullopt;
  }

private:
  void init_env() {
    env_ = builtins::make_default_environment();
    ictx_.sched = sched_;
    ictx_.proc = make_process();
    ictx_.proc->pid = 0;
    apply_chroot(ictx_, app_.root(), "");
    ictx_.host = group_ ? &group_->host() : &app_.exec_async_host();
    register_intrinsics(env_, &ictx_);
  }

  cvc::app &app_;
  async_scheduler *sched_ = nullptr;
  std::string name_;
  intrinsics_context ictx_;
  environment_ptr env_;
  std::unique_ptr<exec_group> group_; // after ictx_ and env_: it goes first
  std::vector<int> pids_;
};

// One run of the generator: a seed, fork-join or continuous, the pool's threads.
class st_run {
public:
  st_run(std::uint64_t seed, bool continuous, unsigned threads, const st_params &p)
      : seed_(seed), continuous_(continuous), p_(p), rng_(seed) {
    app_.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
    app_.root()("state_exec.locks.threading").value(std::string("shared"));
    cvc::pool_options po;
    po.threads = threads;
    po.pump_steps = kStPump;
    app_.exec_pool(po);
  }
  st_run(const st_run &) = delete;
  st_run &operator=(const st_run &) = delete;
  ~st_run() {
    // Groups before group 0, all before the app.
    detach_all();
    for (auto &sl : slots_)
      sl.node.reset();
    g0_.reset();
  }

  // The whole run: true when every check held (failures are reported with the seed).
  bool go();

private:
  enum class kind { sender, receiver, victim, killer, drainer };
  struct proc {
    st_node *node;
    int pid;
    kind k;
    int tag;           // a receiver's index in receivers_
    bool done = false; // a sender or killer seen finished
  };
  struct key {
    std::string name;
    bool broadcast;
    int slot;       // -1: homed at group 0 from the start ("global.*")
    int version;    // the slot's version that made it
    bool live_home; // its first home is alive (else rehomed to group 0)
  };
  struct receiver {
    int key;
    st_node *node;
    int pid;
    bool alive;
  };
  struct message {
    std::string id;
    int key;
  };
  struct slot {
    std::unique_ptr<st_node> node;
    int version = 0;
  };

  std::string label() const {
    return "seed " + std::to_string(seed_) + (continuous_ ? " (continuous" : " (fork-join") +
           ", threads " +
           std::to_string(app_.exec_pool_probe() ? app_.exec_pool_probe()->threads() : 0u) + ")";
  }
  void fail(const std::string &what) {
    ok_ = false;
    if (failures_++ < 20)
      ADD_FAILURE() << label() << ": " << what;
  }
  int pick(int n) { return n <= 0 ? 0 : static_cast<int>(rng_() % static_cast<unsigned>(n)); }
  bool chance(int percent) { return pick(100) < percent; }
  cvc::exec_pool &pool() { return app_.exec_pool(); }

  void install(st_node &n);
  st_node *home_node(int k);
  st_node *receiver_node(int k) { return p_.local ? home_node(k) : random_node(); }
  st_node *make_slot_node(int i);
  void make_keys(int i);
  st_node *random_node();
  int add_receiver(int k, st_node *n);
  void add_sender(st_node &n);
  void add_victim(st_node &n);
  void add_killer(st_node &n);
  std::vector<int> live_keys() const;

  // Run `fn` with n's scheduler held: under with_group for an attached group, else directly.
  void hold(st_node &n, const std::function<void()> &fn) {
    if (attached_ && n.group() && pool().attached(*n.group()))
      pool().with_group(*n.group(), fn);
    else
      fn();
  }
  void pass();
  void act();
  void detach_all();
  void churn(int i);
  bool quiet();
  bool senders_done();
  void settle(const char *what);
  void finish();
  void check();

  const std::uint64_t seed_;
  const bool continuous_;
  const st_params p_;
  std::mt19937_64 rng_;
  bool ok_ = true;
  int failures_ = 0;
  bool attached_ = false; // continuous mode, until the end detaches every group

  // The recorded outcome, written by the natives on whichever thread runs them.
  std::mutex mu_;
  std::vector<std::pair<int, std::string>> received_; // receiver tag, payload
  std::vector<std::string> drained_;

  std::vector<key> keys_;
  std::vector<receiver> receivers_;
  std::vector<message> sent_;
  std::vector<proc> procs_;
  std::set<std::pair<st_node *, int>> paused_;
  int next_sender_ = 0;
  int frames_ = 0;
  int churns_ = 0;
  int host_kills_ = 0, receiver_kills_ = 0, pauses_ = 0, killers_ = 0;

  cvc::app app_; // after the records: the nodes below go before it
  std::unique_ptr<st_node> g0_;
  std::vector<slot> slots_;
};

void st_run::install(st_node &n) {
  builtins::register_fn(n.env(), "rec", [this](std::span<const value_t> a) -> value_t {
    std::lock_guard<std::mutex> lock(mu_);
    received_.emplace_back(static_cast<int>(std::get<std::int64_t>(a[0].v)),
                           std::get<std::string>(a[1].v));
    return nil_value();
  });
  builtins::register_fn(n.env(), "drained", [this](std::span<const value_t> a) -> value_t {
    std::lock_guard<std::mutex> lock(mu_);
    drained_.push_back(std::get<std::string>(a[0].v));
    return nil_value();
  });
  // A home never drops a message (max_pending_messages 0), so every message is accounted for.
  n.sched().max_pending_messages = 0;
}

st_node *st_run::make_slot_node(int i) {
  slot &s = slots_[i];
  const std::string name = "st" + std::to_string(i) + "v" + std::to_string(s.version);
  s.node = std::make_unique<st_node>(app_, name, "docs." + name);
  install(*s.node);
  make_keys(i);
  return s.node.get();
}

void st_run::make_keys(int i) {
  const std::string prefix =
      "docs.st" + std::to_string(i) + "v" + std::to_string(slots_[i].version);
  keys_.push_back({prefix + ".u", false, i, slots_[i].version, true});
  keys_.push_back({prefix + ".b", true, i, slots_[i].version, true});
}

// The node a key is homed at now: its slot's group while that lives, else group 0.
st_node *st_run::home_node(int k) {
  const key &ky = keys_[k];
  return ky.slot >= 0 && ky.live_home ? slots_[ky.slot].node.get() : g0_.get();
}

st_node *st_run::random_node() {
  const int n = static_cast<int>(slots_.size());
  const int k = pick(n + 1);
  return k == n ? g0_.get() : slots_[k].node.get();
}

std::vector<int> st_run::live_keys() const {
  std::vector<int> out;
  for (int k = 0; k < static_cast<int>(keys_.size()); ++k)
    if (keys_[k].live_home)
      out.push_back(k);
  return out;
}

int st_run::add_receiver(int k, st_node *n) {
  const int tag = static_cast<int>(receivers_.size());
  const std::string name = keys_[k].name;
  std::string get;
  switch (pick(3)) {
  case 0: { // a timed receive, its timeout caught
    static constexpr const char *limits[] = {"0.001", "0.003", "0.01"};
    get = "(try (rec " + std::to_string(tag) + " (get-attr (await (dict \"__future__\" \"" + name +
          "\") " + limits[pick(3)] + ") \"payload\")) (catch (TimeoutError e) nil))";
    break;
  }
  default:
    get = "(rec " + std::to_string(tag) + " (get-attr (msg-recv \"" + name + "\") \"payload\"))";
  }
  int pid = -1;
  hold(*n, [&] { pid = n->submit("(while #t " + get + ")"); });
  receivers_.push_back({k, n, pid, true});
  procs_.push_back({n, pid, kind::receiver, tag});
  return tag;
}

void st_run::add_sender(st_node &n) {
  // Messages to random keys: mostly live ones, now and then one whose home was torn down (now homed
  // at group 0), with a little work or a short sleep between.
  std::string body;
  std::vector<int> live = live_keys();
  if (p_.local) { // only the keys homed here
    live.erase(std::remove_if(live.begin(), live.end(), [&](int k) { return home_node(k) != &n; }),
               live.end());
    if (live.empty())
      return;
  }
  for (int m = 0; m < p_.messages; ++m) {
    int k = live.empty() || (!p_.local && chance(10)) ? pick(static_cast<int>(keys_.size()))
                                                      : live[pick(static_cast<int>(live.size()))];
    const std::string id =
        "s" + std::to_string(next_sender_) + "." + std::to_string(m) + "@" + std::to_string(k);
    sent_.push_back({id, k});
    body += " (msg-send \"" + keys_[k].name + "\" \"" + id + "\")";
    switch (pick(4)) {
    case 0:
      body += " (sleep 0.0003)";
      break;
    case 1:
      body += " (for i (range " + std::to_string(pick(20)) + ") nil)";
      break;
    default:
      break;
    }
  }
  ++next_sender_;
  int pid = -1;
  hold(n, [&] { pid = n.submit("(begin" + body + " \"sent\")"); });
  procs_.push_back({&n, pid, kind::sender, -1});
}

void st_run::add_victim(st_node &n) {
  const std::string body =
      chance(50) ? "(while #t (for i (range 10) nil))" : "(while #t (sleep 0.0005))";
  int pid = -1;
  hold(n, [&] { pid = n.submit(body); });
  procs_.push_back({&n, pid, kind::victim, -1});
}

void st_run::add_killer(st_node &n) {
  std::vector<const proc *> victims;
  for (const proc &p : procs_)
    if (p.k == kind::victim)
      victims.push_back(&p);
  if (victims.empty())
    return;
  const int target = victims[pick(static_cast<int>(victims.size()))]->pid;
  int pid = -1;
  hold(n, [&] { pid = n.submit("(begin (kill " + std::to_string(target) + ") \"killed\")"); });
  procs_.push_back({&n, pid, kind::killer, -1});
  ++killers_;
}

// One pass of the groups: a pump_all frame with group 0 first (fork-join), or the attaching
// thread's pump_host or wait_for_work and a pump of group 0 (continuous).
void st_run::pass() {
  if (!attached_) {
    std::vector<exec_group *> gs;
    for (auto &s : slots_)
      gs.push_back(s.node->group());
    pool().pump_all(gs, {kStPump, kStInf}, kStNoDeadline, [this] { g0_->pump(kStPump); });
  } else {
    g0_->pump(kStPump);
    if (!pool().pump_host(0.002))
      pool().wait_for_work(0.001);
  }
  ++frames_;
}

// The host's random actions between passes.
void st_run::act() {
  // Kill a victim: directly, or by the pool's post_control.
  if (chance(20)) {
    std::vector<proc *> victims;
    for (proc &p : procs_)
      if (p.k == kind::victim)
        victims.push_back(&p);
    if (!victims.empty()) {
      proc *v = victims[pick(static_cast<int>(victims.size()))];
      if (chance(50)) {
        control_cmd cmd;
        cmd.what = control_cmd::kind::kill;
        pool().post_control(v->pid, std::move(cmd));
      } else {
        hold(*v->node, [&] { v->node->sched().kill(v->pid); });
      }
      ++host_kills_;
    }
  }
  // Kill a receiver that waits (it holds no message then), and give its key a new one.
  if (chance(10) && !receivers_.empty()) {
    receiver &r = receivers_[pick(static_cast<int>(receivers_.size()))];
    if (r.alive) {
      bool killed = false;
      hold(*r.node, [&] {
        if (r.node->status(r.pid) == process_status::waiting)
          killed = r.node->sched().kill(r.pid);
      });
      if (killed) {
        r.alive = false;
        ++receiver_kills_;
        const int k = r.key;
        add_receiver(k, receiver_node(k));
      }
    }
  }
  // Pause a ready process (a receiver may hold its message while paused): a few tries at random
  // ones, since most wait or have ended. Or resume one.
  if (chance(15)) {
    for (int tries = 0; tries < 8 && !procs_.empty(); ++tries) {
      proc &p = procs_[pick(static_cast<int>(procs_.size()))];
      bool paused = false;
      hold(*p.node, [&] {
        const auto s = p.node->status(p.pid);
        if (s && *s == process_status::ready)
          paused = p.node->sched().pause(p.pid);
      });
      if (paused) {
        paused_.insert({p.node, p.pid});
        ++pauses_;
        break;
      }
    }
  }
  if (chance(15) && !paused_.empty()) {
    auto it = paused_.begin();
    std::advance(it, pick(static_cast<int>(paused_.size())));
    st_node *n = it->first;
    const int pid = it->second;
    hold(*n, [&] { n->sched().resume(pid); });
    paused_.erase(it);
  }
  if (chance(5))
    add_killer(*random_node());
  if (chance(5))
    add_victim(*random_node());
  if (next_sender_ < p_.groups * p_.senders * 2 && chance(10))
    add_sender(*random_node());
  if (!p_.local && frames_ > 0 && frames_ % p_.churn_every == 0)
    churn(pick(static_cast<int>(slots_.size())));
}

// Replace slot i's group: let its senders and killers finish, resume what is paused in it, kill
// its victims, pump it alone (detached first in continuous mode) until its run loop ends with
// nothing ready, so no receiver holds an unrecorded message; then destroy it at once (its teardown
// rehomes what it holds; its waiting receivers die holding nothing) and make the slot's next
// version, with new keys and receivers for them.
void st_run::churn(int i) {
  st_node *n = slots_[i].node.get();
  if (attached_)
    pool().detach(*n->group());
  for (auto it = paused_.begin(); it != paused_.end();) {
    if (it->first == n) {
      n->sched().resume(it->second);
      it = paused_.erase(it);
    } else {
      ++it;
    }
  }
  for (proc &p : procs_)
    if (p.node == n && p.k == kind::victim)
      n->sched().kill(p.pid);
  const auto t0 = st_clock::now();
  for (;;) {
    const std::uint64_t steps = n->pump(kStAlone);
    bool pending_work = false;
    for (proc &p : procs_) {
      if (p.node != n)
        continue;
      const auto s = n->status(p.pid);
      if ((p.k == kind::sender || p.k == kind::killer) && s && !is_finished(*s))
        pending_work = true;
      if (p.k == kind::receiver && s && *s == process_status::ready)
        pending_work = true;
    }
    if (!pending_work && steps < kStAlone)
      break;
    if (st_since(t0) > 60.0) {
      fail("a churned group's senders never finished");
      break;
    }
    if (steps == 0)
      std::this_thread::sleep_for(std::chrono::microseconds(200)); // its senders' sleeps
  }
  for (receiver &r : receivers_)
    if (r.node == n)
      r.alive = false;
  procs_.erase(
      std::remove_if(procs_.begin(), procs_.end(), [n](const proc &p) { return p.node == n; }),
      procs_.end());
  for (key &k : keys_)
    if (k.slot == i && k.version == slots_[i].version)
      k.live_home = false;
  slots_[i].node.reset();
  ++slots_[i].version;
  st_node *fresh = make_slot_node(i);
  if (attached_)
    pool().attach(*fresh->group());
  const int k0 = static_cast<int>(keys_.size()) - 2;
  add_receiver(k0, receiver_node(k0));
  add_receiver(k0 + 1, receiver_node(k0 + 1));
  add_receiver(k0 + 1, receiver_node(k0 + 1));
  add_sender(*fresh);
  ++churns_;
}

bool st_run::senders_done() {
  for (proc &p : procs_) {
    if ((p.k != kind::sender && p.k != kind::killer) || p.done)
      continue;
    hold(*p.node, [&] {
      const auto s = p.node->status(p.pid);
      p.done = !s || is_finished(*s);
    });
    if (!p.done)
      return false;
  }
  return true;
}

// Nothing to pump anywhere: no group wants a pump, group 0 included.
bool st_run::quiet() {
  if (g0_->busy())
    return false;
  for (auto &s : slots_) {
    bool busy = false;
    hold(*s.node, [&] { busy = s.node->busy(); });
    if (busy)
      return false;
  }
  return true;
}

void st_run::settle(const char *what) {
  const auto t0 = st_clock::now();
  int calm = 0;
  while (calm < 3) {
    if (st_since(t0) > 60.0) {
      fail(std::string("never settled ") + what);
      return;
    }
    pass();
    calm = quiet() ? calm + 1 : 0;
  }
}

void st_run::detach_all() {
  if (!attached_)
    return;
  for (auto &sl : slots_)
    if (pool().attached(*sl.node->group()))
      pool().detach(*sl.node->group());
  attached_ = false;
}

// The end, every group detached (so the host reads them between passes, as in fork-join): every
// victim killed and everything resumed; the senders and killers left to finish; every receiver
// killed once it waits (it holds nothing then; a ready one is pumped on until it parks again);
// quiet; then a drainer at each key's home takes what is queued there. Nothing is left queued
// anywhere after that.
void st_run::finish() {
  detach_all();
  for (proc &p : procs_)
    if (p.k == kind::victim)
      p.node->sched().kill(p.pid);
  for (const auto &entry : paused_)
    entry.first->sched().resume(entry.second);
  paused_.clear();
  const auto t0 = st_clock::now();
  while (!senders_done()) {
    if (st_since(t0) > 120.0) {
      fail("the senders never finished");
      return;
    }
    pass();
  }
  const auto t1 = st_clock::now();
  for (;;) {
    bool all = true;
    for (receiver &r : receivers_) {
      if (!r.alive)
        continue;
      const auto s = r.node->status(r.pid);
      if (!s || is_finished(*s)) {
        if (s && *s == process_status::failed)
          fail("receiver " + std::to_string(r.pid) +
               " failed: " + r.node->sched().get_exit_error(r.pid).value_or(""));
        r.alive = false;
      } else if (*s == process_status::waiting) {
        r.node->sched().kill(r.pid);
        r.alive = false;
      } else {
        all = false;
      }
    }
    if (all)
      break;
    if (st_since(t1) > 60.0) {
      fail("a receiver never parked");
      return;
    }
    pass();
  }
  settle("after the receivers' kills");
  // A drainer per key at its home: msg-pending is the home's own count there.
  exec_router &router = app_.exec_router();
  for (const key &k : keys_) {
    const group_ref home = router.home_of(k.name);
    st_node *at = nullptr;
    if (home.is_group0())
      at = g0_.get();
    for (auto &sl : slots_)
      if (sl.node->group() && sl.node->group()->route() == home)
        at = sl.node.get();
    if (!at) {
      fail("no live home for " + k.name);
      continue;
    }
    const int pid = at->submit("(begin (while (> (msg-pending \"" + k.name +
                               "\") 0) (drained (get-attr (msg-recv \"" + k.name +
                               "\") \"payload\"))) \"drained\")");
    procs_.push_back({at, pid, kind::drainer, -1});
  }
  settle("after the drains");
  std::size_t queued = g0_->sched().total_pending_messages();
  for (auto &sl : slots_)
    queued += sl.node->sched().total_pending_messages();
  if (queued != 0)
    fail(std::to_string(queued) + " message(s) still queued after the drains (stranded)");
}

// Every message sent: received (by receivers of its key, each at most once), or drained once,
// never both, never neither. A unicast key's message reaches at most one receiver. That holds for
// keys whose home was torn down too: the teardown forwards its broadcast trackers (S2b.0a's adopt).
void st_run::check() {
  std::map<std::string, std::vector<int>> got;
  std::map<std::string, int> drained;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto &[tag, id] : received_)
      got[id].push_back(tag);
    for (const std::string &id : drained_)
      ++drained[id];
  }
  std::set<std::string> ids;
  int lost = 0, both = 0, twice = 0, misrouted = 0, delivered = 0;
  for (const message &m : sent_) {
    ids.insert(m.id);
    const std::vector<int> &r = got[m.id];
    const int d = drained[m.id];
    for (const int tag : r)
      if (receivers_[tag].key != m.key && misrouted++ < 5)
        fail(m.id + " reached a receiver of " + keys_[receivers_[tag].key].name);
    if (r.empty() && d == 0) {
      if (lost++ < 5)
        fail(m.id + " (to " + keys_[m.key].name + ") was lost");
      continue;
    }
    delivered += r.empty() ? 0 : 1;
    std::set<int> distinct(r.begin(), r.end());
    const bool dup = (!r.empty() && d > 0) || d > 1 || distinct.size() != r.size() ||
                     (!keys_[m.key].broadcast && r.size() > 1);
    if (!dup)
      continue;
    if (!r.empty() && d > 0) {
      if (both++ < 5)
        fail(m.id + " was received and also left queued");
    } else if (twice++ < 5) {
      fail(m.id + " was delivered twice (" + std::to_string(r.size()) + " receipts, " +
           std::to_string(d) + " drained)");
    }
  }
  int phantoms = 0;
  for (const auto &[id, tags] : got)
    if (!ids.count(id) && phantoms++ < 5)
      fail("a receiver got " + id + ", which nobody sent");
  for (const auto &[id, n] : drained)
    if (!ids.count(id) && phantoms++ < 5)
      fail("a drainer found " + id + ", which nobody sent");
  std::printf("%s: %zu messages (%d received, %zu drained), %d passes, %d churns, %d host kills, "
              "%d receiver kills, %d pauses, %d killers; lost %d, duplicated %d, misrouted %d\n",
              label().c_str(), sent_.size(), delivered, drained_.size(), frames_, churns_,
              host_kills_, receiver_kills_, pauses_, killers_, lost, both + twice, misrouted);
  std::fflush(stdout);
}

bool st_run::go() {
  const auto t0 = st_clock::now();
  g0_ = std::make_unique<st_node>(app_);
  install(*g0_);
  keys_.push_back({"global.u", false, -1, 0, true});
  keys_.push_back({"global.b", true, -1, 0, true});
  slots_.resize(p_.groups);
  for (int i = 0; i < p_.groups; ++i)
    make_slot_node(i);
  // Receivers: one per unicast key, two per broadcast key, anywhere; senders and victims.
  for (int k = 0; k < static_cast<int>(keys_.size()); ++k) {
    add_receiver(k, receiver_node(k));
    if (keys_[k].broadcast)
      add_receiver(k, receiver_node(k));
  }
  for (int i = 0; i < p_.groups; ++i) {
    for (int s = 0; s < p_.senders; ++s)
      add_sender(*slots_[i].node);
    if (chance(50))
      add_victim(*slots_[i].node);
  }
  if (continuous_) {
    for (auto &sl : slots_)
      pool().attach(*sl.node->group());
    attached_ = true;
  }
  while (frames_ < p_.min_frames || !senders_done()) {
    if (st_since(t0) > kStRunCeiling) {
      fail("the run's ceiling passed");
      break;
    }
    pass();
    act();
  }
  finish();
  detach_all();
  check();
  return ok_;
}

// Run seed `seed` (its mode and thread count from it), CVC_EXEC_FUZZ set to `fuzz` meanwhile.
bool st_one(std::uint64_t seed, const std::optional<std::string> &fuzz, const st_params &p) {
  static constexpr unsigned kThreads[] = {1, 2, 4};
  st_env_var env("CVC_EXEC_FUZZ", fuzz);
  st_run run(seed, seed % 2 == 1, kThreads[seed % 3], p);
  return run.go();
}

} // namespace

// ST-1 (td 8.8): the generator over 16 groups (fewer in Debug and under a sanitizer), seeds 1-6
// in CTest (fork-join and continuous, at threads 1, 2 and 4); for CVC_EXEC_STRESS_MINUTES
// minutes when it is set (the nightly lane), seed after seed.
TEST(RandomPrograms, ST01_SixteenGroupsLoseAndDuplicateNothing) {
  const st_params p = st_default_params();
  const long minutes = st_env_number("CVC_EXEC_STRESS_MINUTES", 0);
  const auto t0 = st_clock::now();
  std::uint64_t seed = 1;
  int runs = 0;
  for (;; ++seed) {
    if (minutes == 0 && seed > 6)
      break;
    if (minutes > 0 && st_since(t0) > 60.0 * static_cast<double>(minutes))
      break;
    ++runs;
    if (!st_one(seed, std::nullopt, p))
      break; // the first failing seed is reported; the rest would bury it
  }
  std::printf("ST-1: %d run(s)%s in %.1f s\n", runs, p.local ? " (local)" : "", st_since(t0));
}

// ST-2 (td 8.8): the same generator with CVC_EXEC_FUZZ set to the seed (the pool's, the ingress
// posts' and the router's fuzz points): 3 seeds in CTest, CVC_EXEC_STRESS_SEEDS when it is set
// (1000 in the nightly lane).
TEST(RandomPrograms, ST02_TheSameUnderFuzzSeeds) {
  const st_params p = st_default_params();
  const long seeds = st_env_number("CVC_EXEC_STRESS_SEEDS", 3);
  const auto t0 = st_clock::now();
  long runs = 0;
  for (long k = 0; k < seeds; ++k) {
    const std::uint64_t seed = 1000 + static_cast<std::uint64_t>(k);
    ++runs;
    if (!st_one(seed, std::to_string(seed), p))
      break;
  }
  std::printf("ST-2: %ld fuzz seed(s)%s in %.1f s\n", runs, p.local ? " (local)" : "",
              st_since(t0));
}

// --- S3c: moves (S3.md 4) ---
//
// ST-4 (td 8.8; S3.md 4, S3c.4), written against S3c.0's declarations before S3c.1: a soak of
// Ariadne-shaped frames at the state_exec/core level. Four documents, each an exec_group with a
// channel prefix registered as a frame group (an isolated document's group), its programs chrooted
// at its prefix, and its owner's spawn set (drive frame), whose movable children
// (make_spawn_context's default) compute and report to the document by message; forced moves on
// (pool_options::force_process_move, and force_move's group half with it). A frame is one
// pump_all of every document and spawn group: every
// 20th app::exec_pump_frame() (Ariadne's own, at its budget), the rest the host's own pump_all of
// the same groups on a steps-only budget small enough that a child lives across many pumps and is
// moved. Document churn: every few dozen frames a document goes, gracefully (its children left to
// end; each report received exactly once) or abruptly (pool.kill_owner while its children run and
// move; each report received at most once, a child that ended normally exactly once), each report
// carrying a checksum of the child's work, and a new document takes its slot. After each churn,
// and at the end: the router's registrations (the document's prefix, its spawn set, the router's
// on/off), its owner gate (held by nothing, nothing in flight), the directory (none of its pids)
// and the ingress queues (nothing left queued at the document; at the end, nothing anywhere) are
// back at their baseline. At checkpoints between frames the directory holds exactly the processes
// in the groups' tables plus those the owner gates count in flight, and each live child's entry
// names a group of its own set. Knobs as ST-1's: the short form (seeds 1-4: threads 2, 4, 0 and 1,
// seed 2 deterministic; fewer groups and frames in Debug and under a sanitizer), and
// CVC_EXEC_STRESS_MINUTES=<m> runs seed after seed for m minutes (the nightly lane: an hour in
// Release, 10 minutes under TSan).

#include <cvc/core/spawn_set.h>

namespace {

constexpr std::uint64_t kSt4Pump = 300;   // the host's frames: one pump's steps
constexpr int kSt4AriadneFrameEvery = 20; // every 20th frame is app::exec_pump_frame()
constexpr double kSt4WaitCeiling = 60.0;  // a churn's wait (rule 7: a hang guard only)

struct st4_params {
  int set_groups;       // groups per document's spawn set
  int frames;           // a run's frames, before its final teardown
  int churn_every;      // frames between two churns
  int checkpoint_every; // frames between two checkpoints
  int max_children;     // children per spawner, at most
  int max_work;         // a child's loop, at most (at least a fifth of it)
};

st4_params st4_default_params() {
  return st_sanitizer() ? st4_params{2, 160, 40, 10, 4, 300}
         : kStDebug     ? st4_params{2, 240, 50, 10, 5, 400}
                        : st4_params{4, 480, 60, 10, 8, 800};
}

// `s` as a DSL string literal.
std::string st4_lit(const std::string &s) {
  std::string out = "\"";
  for (const char c : s) {
    if (c == '\\' || c == '"')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// A child: `w` rounds of work over its id `n`, then its report "n:acc" to its document.
const char *const kSt4Child =
    "(begin (set n (nth args 0)) (set w (nth args 1)) (set acc 0) (set i 0) "
    "(while (< i w) (begin (set acc (+ acc (% (* i n) 7))) (set i (+ i 1)))) "
    "(msg-send \"rep\" (str-concat (str n) \":\" (str acc))) \"reported\")";

std::int64_t st4_checksum(std::int64_t n, std::int64_t w) {
  std::int64_t acc = 0;
  for (std::int64_t i = 0; i < w; ++i)
    acc += (i * n) % 7;
  return acc;
}

// One document: its group (named, owned and prefixed <name>, its programs chrooted there),
// environment, frame registration, spawn set and collector (owner "st4.collect", so its own
// owner's kill_owner spares it).
struct st4_doc {
  int slot = 0, version = 0;
  std::string name, prefix;
  intrinsics_context ictx;
  environment_ptr env;
  std::unique_ptr<exec_group> group;
  cvc::frame_group_handle frame;
  std::unique_ptr<cvc::spawn_set> set;
  int collector = -1;
  std::vector<int> spawners; // not reaped yet
  std::vector<int> pids;     // every process it ran (its collector and spawners)
};

class st4_run {
public:
  st4_run(std::uint64_t seed, unsigned threads, bool deterministic, const st4_params &p)
      : seed_(seed), threads_(threads), deterministic_(deterministic), p_(p), rng_(seed) {
    app_.root()("state_exec.defaults.limits.async_steps_per_cpu_ms").value(std::string("0"));
    app_.root()("state_exec.locks.threading").value(std::string("shared"));
    cvc::pool_options po;
    po.threads = threads;
    po.deterministic = deterministic;
    po.pump_steps = kSt4Pump;
    po.pump_seconds = kStInf;
    po.force_process_move = true; // the trigger's process moves
    po.force_move = true;         // and each pump on another thread than the group's last
    app_.exec_pool(po);
  }
  st4_run(const st4_run &) = delete;
  st4_run &operator=(const st4_run &) = delete;
  ~st4_run() {
    for (std::unique_ptr<st4_doc> &d : docs_)
      if (d)
        drop(*d);
  }

  bool go();

private:
  struct child {
    std::string doc;
    std::int64_t work = 0;
    int pid = -1; // once its spawner noted it
  };

  std::string label() const {
    return "ST-4 seed " + std::to_string(seed_) + " (threads " + std::to_string(threads_) +
           (deterministic_ ? ", deterministic)" : ")");
  }
  void fail(const std::string &what) {
    ok_ = false;
    if (failures_++ < 20)
      ADD_FAILURE() << label() << ": " << what;
  }
  int pick(int n) { return n <= 0 ? 0 : static_cast<int>(rng_() % static_cast<unsigned>(n)); }
  bool chance(int percent) { return pick(100) < percent; }
  cvc::exec_pool &pool() { return app_.exec_pool(); }

  std::unique_ptr<st4_doc> make_doc(int slot, int version);
  void add_spawner(st4_doc &d);
  void frame();
  void act();
  void sweep();
  void checkpoint();
  bool spawners_done(const st4_doc &d);
  bool frames_until(const std::function<bool()> &done, const std::string &what);
  void close(int slot, bool abrupt, bool replace);
  void account(const st4_doc &d, bool abrupt);
  void drop(st4_doc &d);
  void baseline(const st4_doc &d, const std::vector<int> &pids);

  const std::uint64_t seed_;
  const unsigned threads_;
  const bool deterministic_;
  const st4_params p_;
  std::mt19937_64 rng_;
  bool ok_ = true;
  int failures_ = 0;

  // Written by the documents' natives on whichever thread runs them.
  std::mutex mu_;
  std::map<std::int64_t, child> children_;                  // by id
  std::map<std::string, std::vector<std::string>> reports_; // by document

  std::map<int, process_status> ended_; // a child's status at its reap (the host thread)
  std::int64_t next_id_ = 1;
  int frames_ = 0, docs_made_ = 0, graceful_ = 0, abrupt_ = 0, spawners_ = 0, checkpoints_ = 0;
  std::uint64_t adopted_ = 0, moves_ = 0, adopt_killed_ = 0;
  std::size_t reports_seen_ = 0;
  int killed_children_ = 0;

  cvc::app app_; // after the records: the documents go before it
  std::vector<std::unique_ptr<st4_doc>> docs_;
};

std::unique_ptr<st4_doc> st4_run::make_doc(int slot, int version) {
  auto d = std::make_unique<st4_doc>();
  d->slot = slot;
  d->version = version;
  d->name = "st4d" + std::to_string(slot) + "v" + std::to_string(version);
  d->prefix = d->name;
  exec_group::options o;
  o.name = d->name;
  o.owner = d->name;
  o.app = &app_;
  o.watch_root = &app_.root();
  o.channel_prefixes = {d->prefix};
  d->group = std::make_unique<exec_group>(std::move(o));
  d->group->sched().max_pending_messages = 0; // its home queue drops nothing
  d->env = builtins::make_default_environment();
  d->ictx.sched = &d->group->sched();
  d->ictx.proc = make_process();
  d->ictx.proc->pid = 0;
  apply_chroot(d->ictx, app_.root(), d->prefix);
  d->ictx.host = &d->group->host();
  register_intrinsics(d->env, &d->ictx);
  const std::string doc = d->name;
  builtins::register_fn(d->env, "rec", [this, doc](std::span<const value_t> a) -> value_t {
    std::lock_guard<std::mutex> lock(mu_);
    reports_[doc].push_back(std::get<std::string>(a[0].v));
    return nil_value();
  });
  builtins::register_fn(d->env, "note-child", [this](std::span<const value_t> a) -> value_t {
    std::lock_guard<std::mutex> lock(mu_);
    children_[std::get<std::int64_t>(a[1].v)].pid =
        static_cast<int>(std::get<std::int64_t>(a[0].v));
    return a[0];
  });
  d->frame = app_.register_frame_group(*d->group);
  try {
    cvc::spawn_set::options so;
    so.groups = p_.set_groups;
    so.how = cvc::spawn_set::drive::frame;
    d->set = std::make_unique<cvc::spawn_set>(app_, d->name, std::move(so));
  } catch (const std::exception &e) {
    fail("spawn_set(" + d->name + ") threw: " + e.what());
    d->set.reset();
  }
  execute_options co;
  co.env = environment::extend(d->env);
  co.max_time = kStProcessCeiling;
  co.owner = "st4.collect";
  d->collector = d->group->execute(
      std::string("(while #t (rec (get-attr (msg-recv \"rep\") \"payload\")))"), co);
  d->pids.push_back(d->collector);
  ++docs_made_;
  return d;
}

// A spawner in `d`: 1..max_children children, each with an id of its own and a random work, with
// a little work between the spawns.
void st4_run::add_spawner(st4_doc &d) {
  const int n = 1 + pick(p_.max_children);
  const std::int64_t base = next_id_;
  next_id_ += n;
  std::string works = "(list";
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (int k = 0; k < n; ++k) {
      const std::int64_t w = p_.max_work / 5 + pick(p_.max_work - p_.max_work / 5);
      children_[base + k] = {d.name, w, -1};
      works += " " + std::to_string(w);
    }
  }
  works += ")";
  const std::string script = "(begin (set works " + works + ") (for k (range " + std::to_string(n) +
                             ") (begin (try (note-child (spawn-isolated " + st4_lit(kSt4Child) +
                             " \"c\" 0 (list (+ " + std::to_string(base) +
                             " k) (nth works k))) (+ " + std::to_string(base) +
                             " k)) (catch (RuntimeError e) nil)) (for j (range " +
                             std::to_string(pick(30)) + ") nil))) \"spawned\")";
  execute_options o;
  o.env = environment::extend(d.env);
  o.max_time = kStProcessCeiling;
  const int pid = d.group->execute(script, o);
  d.spawners.push_back(pid);
  d.pids.push_back(pid);
  ++spawners_;
}

// One frame: Ariadne's own every kSt4AriadneFrameEvery, else the host's pump_all of the same
// groups (the documents and their sets' groups) on kSt4Pump steps.
void st4_run::frame() {
  ++frames_;
  if (frames_ % kSt4AriadneFrameEvery == 0) {
    app_.exec_pump_frame();
    return;
  }
  std::vector<exec_group *> gs;
  for (const std::unique_ptr<st4_doc> &d : docs_) {
    if (!d)
      continue;
    gs.push_back(d->group.get());
    if (d->set)
      for (exec_group *g : d->set->groups())
        gs.push_back(g);
  }
  pool().pump_all(gs, {kSt4Pump, kStInf}, kStNoDeadline);
}

// Between frames (no pump runs): reap what ended, in the sets' groups (each child's status
// recorded) and the documents' spawners, as Ariadne's sweep reaps.
void st4_run::sweep() {
  for (const std::unique_ptr<st4_doc> &d : docs_) {
    if (!d)
      continue;
    if (d->set)
      for (exec_group *g : d->set->groups()) {
        async_scheduler::pump_owner_scope token(g->sched());
        for (const process_info &i : g->sched().list_processes())
          if (is_finished(i.status)) {
            ended_[i.pid] = i.status;
            g->sched().reap(i.pid);
          }
      }
    async_scheduler::pump_owner_scope token(d->group->sched());
    for (auto it = d->spawners.begin(); it != d->spawners.end();) {
      const auto i = d->group->sched().get_process_info(*it);
      if (i && is_finished(i->status)) {
        if (i->status == process_status::failed)
          fail("spawner " + std::to_string(*it) + " of " + d->name +
               " failed: " + d->group->sched().get_exit_error(*it).value_or(""));
        d->group->sched().reap(*it);
        it = d->spawners.erase(it);
      } else {
        ++it;
      }
    }
  }
}

// Between frames: the directory holds exactly the processes in the groups' tables plus the entries
// in flight (a spawn entry or an adopt posted and not yet applied, which its owner's gate counts);
// each live child's entry names a group of its own document's set.
void st4_run::checkpoint() {
  ++checkpoints_;
  exec_router &router = app_.exec_router();
  std::size_t tables = 0;
  std::uint64_t in_flight = 0;
  std::map<std::string, std::vector<group_ref>> sets;
  for (const std::unique_ptr<st4_doc> &d : docs_) {
    if (!d)
      continue;
    tables += d->group->sched().list_processes().size();
    if (d->set)
      for (exec_group *g : d->set->groups()) {
        tables += g->sched().list_processes().size();
        sets[d->name].push_back(g->route());
      }
    in_flight += router.owner_gate(d->name)->in_flight();
  }
  const std::size_t entries = router.directory().size();
  if (entries != tables + in_flight)
    fail("checkpoint " + std::to_string(checkpoints_) + ": the directory has " +
         std::to_string(entries) + " entries, the tables " + std::to_string(tables) +
         " processes and " + std::to_string(in_flight) + " in flight");
  std::lock_guard<std::mutex> lock(mu_);
  for (const auto &[id, c] : children_) {
    if (c.pid < 0 || ended_.count(c.pid) || !sets.count(c.doc))
      continue;
    const std::optional<directory_entry> e = router.directory().find(c.pid);
    const std::vector<group_ref> &own = sets[c.doc];
    if (!e)
      fail("child " + std::to_string(c.pid) + " of " + c.doc + " is live and in no group");
    else if (std::find(own.begin(), own.end(), e->group) == own.end())
      fail("child " + std::to_string(c.pid) + " of " + c.doc + " is outside its set");
  }
}

bool st4_run::spawners_done(const st4_doc &d) {
  for (const int pid : d.spawners) {
    const auto i = d.group->sched().get_process_info(pid);
    if (i && !is_finished(i->status))
      return false;
  }
  return true;
}

bool st4_run::frames_until(const std::function<bool()> &done, const std::string &what) {
  const auto t0 = st_clock::now();
  while (!done()) {
    if (st_since(t0) > kSt4WaitCeiling) {
      fail("never " + what);
      return false;
    }
    frame();
    sweep();
  }
  return true;
}

// The host's random actions between frames.
void st4_run::act() {
  sweep();
  if (frames_ % p_.checkpoint_every == 0)
    checkpoint();
  if (frames_ % p_.churn_every == 0)
    close(pick(static_cast<int>(docs_.size())), chance(40), true);
  if (chance(15)) {
    st4_doc &d = *docs_[pick(static_cast<int>(docs_.size()))];
    if (d.set && d.spawners.size() < 2)
      add_spawner(d);
  }
}

// Every report `d` got: from a child of its own, its checksum right, at most once; exactly once
// for each child that ended normally (graceful: every child).
void st4_run::account(const st4_doc &d, bool abrupt) {
  std::lock_guard<std::mutex> lock(mu_);
  std::map<std::int64_t, int> got;
  const std::vector<std::string> &reports = reports_[d.name];
  reports_seen_ += reports.size();
  for (const std::string &r : reports) {
    const std::size_t colon = r.find(':');
    const std::int64_t id = colon == std::string::npos ? -1 : std::stoll(r.substr(0, colon));
    const auto it = children_.find(id);
    if (it == children_.end() || it->second.doc != d.name) {
      fail(d.name + " got a report from no child of its own: " + r);
      continue;
    }
    if (std::stoll(r.substr(colon + 1)) != st4_checksum(id, it->second.work))
      fail(d.name + " got a wrong checksum: " + r + " (work " + std::to_string(it->second.work) +
           ")");
    ++got[id];
  }
  int lost = 0, twice = 0;
  for (const auto &[id, c] : children_) {
    if (c.doc != d.name)
      continue;
    const int n = got[id];
    if (n > 1 && twice++ < 5)
      fail(d.name + ": child " + std::to_string(id) + "'s report came " + std::to_string(n) +
           " times");
    const auto st = c.pid >= 0 ? ended_.find(c.pid) : ended_.end();
    const bool normal = st != ended_.end() && st->second == process_status::terminated;
    if (st != ended_.end() && st->second == process_status::killed)
      ++killed_children_;
    if (st != ended_.end() && st->second == process_status::failed)
      fail(d.name + ": child " + std::to_string(c.pid) + " failed");
    if ((normal || !abrupt) && n == 0 && lost++ < 5)
      fail(d.name + ": child " + std::to_string(id) + " (pid " + std::to_string(c.pid) + ", " +
           (st == ended_.end() ? std::string("never ended here") : to_string(st->second)) +
           ") sent no report");
    if (st == ended_.end() && n > 0 && c.pid >= 0)
      fail(d.name + ": child " + std::to_string(c.pid) + " never existed and reported");
  }
}

// Tear `d` down as a host does: pool.kill_owner first (as Ariadne's ~Impl), the set (its groups'
// move counts kept first), its frame registration, the group (its collector killed there), the
// environment.
void st4_run::drop(st4_doc &d) {
  try {
    pool().kill_owner(d.name);
  } catch (const std::exception &e) {
    fail("kill_owner(" + d.name + ") threw: " + e.what());
  }
  if (d.set)
    for (exec_group *g : d.set->groups()) {
      const async_scheduler::move_stats m = g->sched().move_counters();
      adopted_ += m.adopted;
      moves_ += m.moves;
      adopt_killed_ += m.adopt_killed;
    }
  d.set.reset();
  d.frame.reset();
  d.group.reset();
  d.env.reset();
}

// After `d` went: its prefix and spawn set unregistered, its gate held by nothing (nothing in
// flight, not closing), none of its pids (its own processes and its children) in the directory.
void st4_run::baseline(const st4_doc &d, const std::vector<int> &pids) {
  exec_router &router = app_.exec_router();
  if (router.spawn_targets_of(d.name))
    fail("the spawn set of " + d.name + " is still registered");
  if (router.prefix_registered(d.prefix))
    fail("the prefix " + d.prefix + " is still registered");
  {
    const auto gate = router.owner_gate(d.name);
    if (gate.use_count() != 1)
      fail("the owner gate of " + d.name + " is still held (" + std::to_string(gate.use_count()) +
           " holders)");
    if (gate->in_flight() != 0 || gate->closing())
      fail("the owner gate of " + d.name + " counts " + std::to_string(gate->in_flight()) +
           " in flight" + (gate->closing() ? ", closing" : ""));
  }
  int left = 0;
  for (const int pid : pids)
    if (router.directory().find(pid) && left++ < 5)
      fail("pid " + std::to_string(pid) + " of " + d.name + " is still in the directory");
}

// Close slot `slot`'s document (and, with `replace`, make the next in its slot). Graceful: its
// spawners finish and every child ends (or the wait's ceiling fails the run). Abrupt:
// pool.kill_owner now, while its children run and move; when it returns nothing of the owner is
// live and nothing in flight. Either way the reports in flight to it are taken (its home queue
// empties, its collector waits), then its accounts are checked, it goes, and its baseline is
// checked.
void st4_run::close(int slot, bool abrupt, bool replace) {
  st4_doc &d = *docs_[slot];
  if (abrupt) {
    ++abrupt_;
    // A spawner first, and frames until a child of it has taken steps in one of the set's groups
    // (or the spawner ended with none running): the kill then meets children mid-work, some of
    // them moving.
    if (d.set) {
      const std::int64_t first = next_id_;
      add_spawner(d);
      const std::vector<exec_group *> sg = d.set->groups();
      frames_until(
          [&] {
            std::vector<int> started;
            {
              std::lock_guard<std::mutex> lock(mu_);
              for (auto it = children_.find(first); it != children_.end(); ++it)
                if (it->second.pid >= 0 && !ended_.count(it->second.pid))
                  started.push_back(it->second.pid);
            }
            for (const int pid : started)
              for (exec_group *g : sg)
                if (const auto i = g->sched().get_process_info(pid))
                  if (i->step_count > 0 && !is_finished(i->status))
                    return true;
            return spawners_done(d) && started.empty();
          },
          d.name + "'s new children started");
    }
    try {
      pool().kill_owner(d.name);
    } catch (const std::exception &e) {
      fail("kill_owner(" + d.name + ") threw: " + e.what());
    }
    std::size_t live = 0;
    if (d.set)
      for (exec_group *g : d.set->groups())
        live += g->sched().live_processes();
    if (live != 0)
      fail(d.name + ": " + std::to_string(live) + " of its children live after kill_owner");
    if (!spawners_done(d))
      fail(d.name + ": a spawner is live after kill_owner");
    if (app_.exec_router().owner_gate(d.name)->in_flight() != 0)
      fail(d.name + ": its gate counts entries in flight after kill_owner");
  } else {
    ++graceful_;
    frames_until(
        [&] {
          if (!spawners_done(d))
            return false;
          std::lock_guard<std::mutex> lock(mu_);
          for (const auto &[id, c] : children_)
            if (c.doc == d.name && (c.pid < 0 || !ended_.count(c.pid)))
              return false; // not spawned, or not ended (and reaped by the sweep) yet
          return true;
        },
        d.name + "'s children all ended");
  }
  const std::string key = resolve_channel_key(d.ictx.root_path, "rep");
  frames_until(
      [&] {
        const auto i = d.group->sched().get_process_info(d.collector);
        return !d.group->wants_pump() && d.group->sched().pending_message_count(key) == 0 && i &&
               i->status == process_status::waiting;
      },
      d.name + "'s reports were all taken");
  sweep();
  account(d, abrupt);
  const async_scheduler::ingress_stats in = d.group->sched().ingress_counters();
  if (in.ingress_refused + in.pending_dropped != 0)
    fail(d.name + " refused or dropped messages");
  std::vector<int> pids = d.pids;
  {
    std::lock_guard<std::mutex> lock(mu_);
    for (const auto &[id, c] : children_)
      if (c.doc == d.name && c.pid >= 0)
        pids.push_back(c.pid);
  }
  drop(d);
  baseline(d, pids);
  const int version = d.version + 1;
  if (replace)
    docs_[slot] = make_doc(slot, version);
  else
    docs_[slot].reset();
}

bool st4_run::go() {
  const auto t0 = st_clock::now();
  exec_router &router = app_.exec_router();
  const std::size_t entries0 = router.directory().size();
  const bool active0 = router.active();
  docs_.resize(4);
  for (int s = 0; s < 4; ++s)
    docs_[s] = make_doc(s, 0);
  while (frames_ < p_.frames) {
    if (st_since(t0) > kStRunCeiling) {
      fail("the run's ceiling passed");
      break;
    }
    frame();
    act();
  }
  // The end: every document closed gracefully, then nothing of any is left. (After a failure the
  // destructor drops what is left, unchecked.)
  if (!ok_)
    return false;
  for (int s = 0; s < 4; ++s)
    close(s, false, false);
  if (!ok_)
    return false;
  if (router.directory().size() != entries0)
    fail("the directory has " + std::to_string(router.directory().size()) +
         " entries at the end, " + std::to_string(entries0) + " at the start");
  if (router.active() != active0)
    fail("the router is " + std::string(router.active() ? "on" : "off") + " at the end");
  // Group 0: anything posted there drained by Ariadne's frames, then nothing queued.
  for (int k = 0; k < 3; ++k)
    app_.exec_pump_frame();
  async_scheduler &g0 = app_.exec_scheduler();
  if (g0.has_pending_ingress() || g0.total_pending_messages() != 0)
    fail("group 0 has something queued at the end");
  if (adopted_ == 0)
    fail("forced moves moved no child (" + std::to_string(pool().stats().forced_moves) +
         " forced moves posted)");
  std::size_t children = 0;
  {
    std::lock_guard<std::mutex> lock(mu_);
    children = children_.size();
  }
  std::printf("%s: %d frames, %d documents (%d closed gracefully, %d abruptly), %d spawners, "
              "%zu children (%d killed by a churn), %zu reports, %d checkpoints; %llu forced moves "
              "posted, %llu children moved, %llu adopted, %llu adopts killed\n",
              label().c_str(), frames_, docs_made_, graceful_, abrupt_, spawners_, children,
              killed_children_, reports_seen_, checkpoints_,
              static_cast<unsigned long long>(pool().stats().forced_moves),
              static_cast<unsigned long long>(moves_), static_cast<unsigned long long>(adopted_),
              static_cast<unsigned long long>(adopt_killed_));
  std::fflush(stdout);
  return ok_;
}

bool st4_one(std::uint64_t seed, const st4_params &p) {
  static constexpr unsigned kThreads[] = {1, 2, 4, 0};
  st4_run run(seed, kThreads[seed % 4], seed % 4 == 2, p);
  return run.go();
}

} // namespace

// ST-4 (td 8.8): four isolated documents with spawn sets, document churn and forced moves, every
// report accounted for and every registry, gate, directory entry and queue back at its baseline
// after each document goes and at the end. Seeds 1-4 in CTest; for CVC_EXEC_STRESS_MINUTES
// minutes when it is set (the nightly lane), seed after seed.
TEST(RandomPrograms, ST04_IsolatedDocumentsReturnToBaseline) {
  const st4_params p = st4_default_params();
  const long minutes = st_env_number("CVC_EXEC_STRESS_MINUTES", 0);
  const auto t0 = st_clock::now();
  int runs = 0;
  for (std::uint64_t seed = 1;; ++seed) {
    if (minutes == 0 && seed > 4)
      break;
    if (minutes > 0 && st_since(t0) > 60.0 * static_cast<double>(minutes))
      break;
    ++runs;
    if (!st4_one(seed, p))
      break; // the first failing seed is reported; the rest would bury it
  }
  std::printf("ST-4: %d run(s) in %.1f s\n", runs, st_since(t0));
}

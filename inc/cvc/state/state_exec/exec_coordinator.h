/*
  Copyright 2026 The University of Texas at Austin

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

/**
 * @file exec_coordinator.h
 * @brief Distributed execution coordinator for multi-node scheduling.
 *
 * Manages leader election (bully algorithm), cross-node process submission,
 * live process migration, cluster-wide observation (ps/stats), and
 * remote administration (pause/resume/kill/policy broadcast).  Communicates
 * via cvc::state_message_bus or cvc::state_cluster_shard.
 */
#ifndef CVC_STATE_EXEC_EXEC_COORDINATOR_H
#define CVC_STATE_EXEC_EXEC_COORDINATOR_H

#include <atomic>
#include <chrono>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/resource_policy.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cvc {
class app;
class state;
class state_cluster_shard;
class state_cluster_membership;
struct state_message;
class state_message_bus;
struct membership_event;
} // namespace cvc

namespace cvc::state_exec {

// ---------------------------------------------------------------------------
// Content types for state_exec OOB messages
// ---------------------------------------------------------------------------
inline constexpr const char *MIME_EXEC_ELECTION = "application/x-state-exec-election";
inline constexpr const char *MIME_EXEC_HEARTBEAT = "application/x-state-exec-heartbeat";
inline constexpr const char *MIME_EXEC_SUBMIT = "application/x-state-exec-submit";
inline constexpr const char *MIME_EXEC_MIGRATE = "application/x-state-exec-migrate";
inline constexpr const char *MIME_EXEC_CONTROL = "application/x-state-exec-control";
inline constexpr const char *MIME_EXEC_STATUS = "application/x-state-exec-status";
inline constexpr const char *MIME_EXEC_POLICY = "application/x-state-exec-policy";

// ---------------------------------------------------------------------------
// Message path prefixes
// ---------------------------------------------------------------------------
inline constexpr const char *PATH_EXEC_PREFIX = "__state_exec";

// ---------------------------------------------------------------------------
// Result types
// ---------------------------------------------------------------------------

struct submit_result {
  int pid = -1;
  bool accepted = false;
  std::string error;
  std::string node_id;
};

struct migrate_result {
  bool success = false;
  int new_pid = -1;
  std::string target_node;
  std::string error;
};

struct cluster_process_info {
  process_info info;
  std::string node_id;
};

struct cluster_exec_stats {
  scheduler_stats local;
  std::unordered_map<std::string, scheduler_stats> per_node;
  int total_processes = 0;
  int total_running = 0;
};

struct coordinator_stats {
  uint64_t elections_initiated = 0;
  uint64_t elections_won = 0;
  uint64_t submissions_received = 0;
  uint64_t submissions_accepted = 0;
  uint64_t submissions_rejected = 0;
  uint64_t migrations_initiated = 0;
  uint64_t migrations_completed = 0;
  uint64_t migrations_failed = 0;
  uint64_t admin_commands = 0;
  uint64_t heartbeats_sent = 0;
  uint64_t heartbeats_received = 0;
  uint64_t status_broadcasts = 0;
  /// Submitted or migrated processes whose priority was clamped to resource_policy::priority_floor.
  uint64_t priority_clamped = 0;
  /// Migrations sent whose source process could not be killed (its kill threw twice before
  /// killing it): the process is left paused on the source, never resumed, rather than run on
  /// both nodes. A host decides what becomes of it (admin_kill, or resume to keep it here).
  uint64_t migrations_kill_failed = 0;
  /// S2c.5: job groups whose pump failed (exec_pool::take_failed) on a pool-attached coordinator:
  /// their jobs were killed, and service_jobs attached the group again.
  uint64_t job_groups_failed = 0;
};

// ---------------------------------------------------------------------------
// exec_coordinator — distributed scheduling coordinator
//
// Implements Steps 28-32 of the state_exec porting plan:
//   28. Leader election, heartbeat, handoff via state_message_bus
//   29. Process submission via OOB messages with policy validation
//   30. Process migration (pause → serialize → send → resume)
//   31. Cross-cluster observation (ps-all, cluster_stats)
//   32. Admin controls via message bus
//
// The coordinator runs on every node. Exactly one node per cluster
// is elected leader (the "scheduling node"). Clients may submit
// processes to any node; non-leaders forward to the current leader.
//
// Election uses a bully-style protocol over OOB messages:
//   - Triggered on leader failure (peer_dead/peer_evicted)
//   - Higher node_id wins ties; timestamp breaks further ties
//   - Timeout-based convergence (no distributed consensus required)
//
// Threads (docs/STATE_EXEC_THREADED.md 4.12): on_message runs on whatever thread the bus admits
// on, so what it does to the scheduler is posted (scheduler::post_control) and applied between
// the scheduler's steps, on its thread: control commands, submissions and the migrate ingest.
// migrate() and the local admin_*() calls post too, so any thread may call them. submit(),
// ps_all(), cluster_stats(), emit_heartbeat() and emit_status_broadcast() read or change the
// scheduler directly: they are scheduler-thread calls, as the scheduler's own are.
//
// On the app's pool (S2c.5; S2-Q14, AR-7): attach_pool instead of attach_scheduler runs this
// node's jobs in long-lived job groups (attach_pool below). There every call above may come from
// any thread: submissions are placed (spawn_set::spawn), controls are routed (exec_router::
// post_control), and ps_all, cluster_stats and the heartbeat's figures read the job groups'
// published rows (S2-Q9); their stats' priority_clamped is 0 (a row carries no such count).
// migrate() and an incoming migrate are refused by name until Stage M's PR E (SM2-Q10).
// detach_pool waits for the submissions, controls and reads in progress on other threads and
// refuses later ones ("no scheduler attached", false, nothing listed), so a bus thread needs no
// stop() first; it drops the own-group jobs still queued. The sync paths are unchanged.
// ---------------------------------------------------------------------------
class exec_coordinator {
public:
  struct config {
    std::chrono::milliseconds heartbeat_interval{2000};
    std::chrono::milliseconds election_timeout{3000};
    int election_priority = 0; // higher = more likely leader
  };

  exec_coordinator();
  /// With a scheduler attached: on its thread, or while nothing pumps it. With a pool attached: on
  /// the attaching thread, outside pool work (service_jobs); it aborts off that thread and in pool
  /// work, where detach_pool would throw. It stops, then detaches the pool.
  ~exec_coordinator();

  exec_coordinator(const exec_coordinator &) = delete;
  exec_coordinator &operator=(const exec_coordinator &) = delete;

  // -- Wiring (call before start()) --
  /// Exclusive with attach_pool: std::logic_error when a pool is attached.
  void attach_scheduler(scheduler *sched);

  // -- On the app's pool (S2c.5; S2-Q14, td 4.12, AR-7) --
  /// Where a job submitted to a pool-attached coordinator runs: a shared job group (the one with
  /// the fewest live processes), or a group of its own, made for it and destroyed once it ended
  /// and was reaped (the per-job opt-in).
  enum class job_group { shared, own };
  /// Run this node's jobs on `app`'s pool (app::exec_pool()) instead of a scheduler: a spawn set
  /// (cvc::spawn_set, drive::attached) of `groups` job groups (0: the pool's threads, at least 1)
  /// under owner "coordinator:<node_id>", attached on this thread, which services them
  /// (service_jobs). Call set_node_id first, and before start(). Exclusive with attach_scheduler,
  /// and attached once: std::logic_error otherwise. Test-only for now (S2c; D5): the CLI keeps
  /// attach_scheduler. `app` must outlive the coordinator, or detach_pool.
  /// Every job runs under the owner "coordinator:<node_id>", whatever execute_options::owner the
  /// submitter gave (the sync path keeps it). max_processes counts the jobs live in the groups,
  /// with the own-group jobs queued or being started; a job that ended and was not reaped yet
  /// counts no longer (the sync path counts it until its reap). While a job moves between two job
  /// groups (exec_pool::move, a forced move) the count is approximate: the check reads the groups
  /// one after another, so for an instant it can count the job 0 or 2 times.
  void attach_pool(cvc::app &app, int groups = 0);
  /// The attaching thread (std::logic_error off it): service the job groups once
  /// (spawn_set::service), reap the jobs that ended (under each group's token), and destroy own
  /// groups left with no process. Whether it did anything. Nothing with no pool attached.
  /// Nothing (false) inside pool work: a callback's call waits for the next one. Pool work is this
  /// call, a pool callback (a host-queue entry: a deferred on_complete or a host body, which
  /// pump_host, wait_for_work, with_group and detach run) and a pump of one of the coordinator's
  /// groups (an inline on_complete, at threads 0). A host's own with_group or kill_owner drain of
  /// the coordinator's groups on this thread is not detected: a job's callback run there must not
  /// call detach_pool. A job's callback in pool work has its own-group submissions queued for the
  /// next call, and its detach_pool refused. A failed job group is attached again; one whose
  /// attach throws is tried again at each call, and what is placed there is killed meanwhile (the
  /// set still places in it). A failed group that is not the coordinator's (one the host attached
  /// on this thread) is logged and left detached: a host attaches no other group on the
  /// coordinator's attaching thread.
  bool service_jobs();
  /// The attaching thread, outside pool work (service_jobs; std::logic_error off that thread and
  /// in pool work, before anything is torn down): kill this node's jobs and tear the job groups
  /// down (the spawn set's teardown), so no job of it is left. The destructor does it when it was
  /// not called. Nothing with no pool attached.
  void detach_pool();
  bool pool_attached() const noexcept;
  void attach_shard(cvc::state_cluster_shard *shard);
  void attach_membership(cvc::state_cluster_membership *membership);
  void attach_message_bus(cvc::state_message_bus *bus);
  void set_resource_policy(const resource_policy &policy);
  void set_config(const config &cfg);
  void set_node_id(const std::string &node_id);
  void set_cluster_id(const std::string &cluster_id);

  // -- Lifecycle --
  void start();
  void stop();
  bool is_running() const noexcept { return running_; }

  // -- Election (Step 28) --
  bool is_leader() const noexcept { return is_leader_; }
  std::string leader_node_id() const;
  void request_election();

  // -- Process submission (Step 29) --
  /// Locally (as the leader, or with no leader known) a scheduler-thread call: it executes on the
  /// scheduler directly. Otherwise it forwards to the leader.
  submit_result submit(const std::string &script, const execute_options &opts = {});
  submit_result submit(const char *script, const execute_options &opts = {}) {
    return submit(std::string(script), opts);
  }
  submit_result submit(const value_t &expr, const execute_options &opts = {});
  /// S2c.5: on a pool-attached coordinator, `where` chooses the job's group (job_group); a
  /// forwarded submission carries it to the leader. With a scheduler attached it is ignored.
  /// An own-group job submitted off the attaching thread, or on it in pool work (service_jobs), is
  /// queued for the next service_jobs, and the result is pending, as a forwarded one's is:
  /// {-1, true, "", this node's id}.
  submit_result submit(const std::string &script, const execute_options &opts, job_group where);

  // -- Process migration (Step 30) --
  /// Asynchronous: with no scheduler, or `target_node_id` this node, it fails here. Otherwise it
  /// posts one entry that pauses `pid`, serializes it, sends it and kills it on the scheduler's
  /// thread, and returns {true, -1, target_node_id, ""}: requested. A failure there (a pid that
  /// is gone, or neither ready nor running, or a send that throws, after which the process is
  /// resumed) is counted in stats().migrations_failed; a migration sent, in migrations_initiated.
  /// A sent migration whose source can't be killed leaves it paused (migrations_kill_failed).
  migrate_result migrate(int pid, const std::string &target_node_id);

  // -- Cross-cluster observation (Step 31) --
  /// Scheduler-thread calls: they read the scheduler directly, not posted, so a host with no
  /// pump thread can call them between steps. On a pool, any thread: they read the job groups'
  /// published rows (S2c.5).
  std::vector<cluster_process_info> ps_all() const;
  cluster_exec_stats cluster_stats() const;

  // -- Admin controls (Step 32) --
  /// On this node (`node_id` empty or its own) the command is posted to the scheduler
  /// (post_control) and applied at its next step, so any thread may call them: true once posted,
  /// false with no scheduler attached. On a pool it is routed to the job's group (route_control):
  /// false for a pid that is not this node's job. On another node it is a control message: true
  /// once sent.
  bool admin_pause(int pid, const std::string &node_id = {});
  bool admin_resume(int pid, const std::string &node_id = {});
  bool admin_kill(int pid, const std::string &node_id = {});
  /// Set process `pid`'s base priority on `node_id` (empty: this node), unchecked, as a host does
  /// (docs/STATE_EXEC_LOCKS.md 7.4). Locally it is posted to the scheduler (post_control) and
  /// applied at its next step, so any thread may call it; remotely it is a control message. True
  /// once posted or sent; false with no scheduler attached (on a pool, routed as admin_kill is).
  bool admin_set_priority(int pid, const std::string &node_id, int priority);
  bool admin_set_policy(const resource_policy &policy, const std::string &target_cluster = {});
  bool admin_handoff(const std::string &target_node_id);

  // -- Stats --
  coordinator_stats stats() const;

  // -- Message handling (public for testing) --
  void on_message(const cvc::state_message &msg);
  void on_membership_event(int kind, const std::string &node_id);

  // -- Heartbeat (public for testing) --
  /// Scheduler-thread calls, as ps_all() is: they read the scheduler's stats and processes. On a
  /// pool, any thread: they read the job groups' published rows (S2c.5).
  void emit_heartbeat();
  void emit_status_broadcast();

  // -- Serialization helpers --
  static std::string serialize_scheduler_stats(const scheduler_stats &s);
  static bool deserialize_scheduler_stats(const std::string &json, scheduler_stats &out);
  static std::string serialize_process_info(const process_info &pi);
  static bool deserialize_process_info(const std::string &json, process_info &out);
  static std::string serialize_process_list(const std::vector<process_info> &procs);
  static bool deserialize_process_list(const std::string &json, std::vector<process_info> &out);
  static std::string serialize_resource_policy(const resource_policy &p);
  static bool deserialize_resource_policy(const std::string &json, resource_policy &out);

private:
  // Election protocol
  void start_election();
  void declare_victory();
  void accept_leader(const std::string &node_id);

  // Message dispatch
  void handle_election(const cvc::state_message &msg);
  void handle_heartbeat(const cvc::state_message &msg);
  void handle_submit(const cvc::state_message &msg);
  void handle_migrate(const cvc::state_message &msg);
  void handle_control(const cvc::state_message &msg);
  void handle_status(const cvc::state_message &msg);
  void handle_policy(const cvc::state_message &msg);

  // Submit helpers (on `s`'s thread)
  submit_result submit_local(scheduler &s, const std::string &script, const execute_options &opts);
  // `policy`'s priority_floor applied to `opts`: the floor, and a better priority clamped to it
  // (counted in priority_clamped).
  void apply_priority_floor(const resource_policy &policy, execute_options &opts);
  submit_result submit_local(scheduler &s, const value_t &expr, const execute_options &opts);
  void send_submit_response(const std::string &reply_path, const submit_result &result);

  // Migration helpers (on `s`'s thread)
  std::string serialize_process_for_migration(scheduler &s, int pid);
  int ingest_migrated_process(scheduler &s, const std::string &data);
  // migrate()'s posted entry: pause, serialize, send, kill.
  void migrate_posted(scheduler &s, int pid, const std::string &target_node_id);
  // handle_migrate's posted ingest: the process, the ack to the source, the count.
  void ingest_posted(scheduler &s, const std::string &source_node, int64_t source_pid,
                     const std::string &process_data);

  // Post `body` to the scheduler as a query entry, run on its thread with this coordinator while
  // it lives (alive_). False with no scheduler attached.
  bool post_entry(std::function<void(exec_coordinator &, scheduler &)> body);

  // policy_, read under remote_mu_: a bus thread may replace it (handle_policy) meanwhile.
  resource_policy policy_snapshot() const;

  // S2c.5, on the app's pool (exec_coordinator.cpp has the rules). A submission here, validated as
  // submit_local validates: placed in a job group, or run in a group of its own (the attaching
  // thread) or queued for service_jobs (any other thread). Any thread.
  submit_result submit_pool(const std::string &script, const execute_options &opts,
                            job_group where);
  // A forwarded submission (not the leader): the message to the leader, and the pending result.
  submit_result forward_submit(const std::string &script, const execute_options &opts,
                               bool own_group);
  // D2: where every local control goes (admin_* on this node, handle_control): on a pool, through
  // the app's router to the job's group; with a scheduler, its post_control. True once posted.
  bool route_control(int pid, control_cmd cmd);
  // S2-Q9: this node's jobs as their groups last published them, into `out`; false with no pool.
  bool pool_rows(std::vector<process_info> &out) const;
  // pool_rows, and their stats into `out`, total_steps with the reaped jobs' steps (R2b SF-3).
  bool pool_stats(std::vector<process_info> &rows, scheduler_stats &out) const;
  // Tests only (exec_coordinator.cpp): `fn` is called at the pool's interleaving points, by name.
  // Set unless one is; an empty `fn` clears it. Takes pool_mu_ exclusively.
  friend void pool_test_point_for_test(exec_coordinator &c, std::function<void(const char *)> fn);
  // Tests only (exec_coordinator.cpp): before attach_pool, `fn` for the groups it makes (the job
  // groups through spawn_set::options, the own groups as they are made) as their
  // exec_group::options::pump_hook_for_test.
  friend void pool_pump_hook_for_test(exec_coordinator &c, std::function<void(exec_group &)> fn);

  // Message sending
  void send_message(const std::string &path, const std::string &content_type,
                    const std::string &payload);

  // Configuration
  config cfg_;
  std::string node_id_;
  std::string cluster_id_;

  // Attached components (non-owning)
  scheduler *sched_ = nullptr;
  // S2c.5: the job groups, the app and the own groups of a pool-attached coordinator
  // (exec_coordinator.cpp); null with none attached. Set and reset only on the attaching thread,
  // under pool_mu_ held exclusively; another thread reads it under pool_mu_ shared, for the whole
  // of its use (a submission, a control, a read), so detach_pool waits for those in progress and
  // none starts on a pool it tears down. pool_on_ says whether it is set, lock-free.
  struct pool_state;
  std::unique_ptr<pool_state> pool_;
  mutable std::shared_mutex pool_mu_;
  std::atomic<bool> pool_on_{false};
  // The steps of the jobs service_jobs reaped, and the most total_steps pool_stats gave, so a
  // pool's total_steps is cumulative, as get_stats' is (R2b SF-3).
  std::atomic<std::uint64_t> pool_reaped_steps_{0};
  mutable std::atomic<std::uint64_t> pool_steps_seen_{0};
  std::function<void(exec_group &)> pool_pump_hook_; // pool_pump_hook_for_test's, tests only
  cvc::state_cluster_shard *shard_ = nullptr;
  cvc::state_cluster_membership *membership_ = nullptr;
  cvc::state_message_bus *bus_ = nullptr;
  resource_policy policy_; // guarded by remote_mu_

  // The token the scheduler's posted entries hold weakly, never a bare this, reset by the
  // destructor: an entry applied, or dropped by the scheduler's destructor, after the coordinator
  // is gone does nothing. It makes leftover entries harmless; it doesn't wait for one running, so
  // the coordinator is destroyed on its scheduler's thread or while nothing pumps the scheduler
  // (as the CLI and the tests do).
  std::shared_ptr<exec_coordinator *> alive_ = std::make_shared<exec_coordinator *>(this);

  // Runtime state
  std::atomic<bool> running_{false};
  std::atomic<bool> is_leader_{false};
  std::atomic<bool> election_in_progress_{false};
  mutable std::mutex leader_mu_;
  std::string leader_node_id_;
  // When this node's last election began, as steady_clock ticks since its epoch. start_election
  // writes it from the host, the membership callback or a bus thread, and handle_heartbeat reads
  // it on a bus thread, so it is atomic. It is stored before election_in_progress_ is set, so a
  // reader that sees an election in progress reads its start, not an earlier one's.
  std::atomic<std::chrono::steady_clock::duration::rep> election_start_ticks_{0};

  // Subscription tracking
  uint64_t bus_sub_id_ = 0;
  size_t membership_cb_id_ = 0;

  // Remote state cache (from heartbeats/status broadcasts)
  mutable std::mutex remote_mu_;
  std::unordered_map<std::string, scheduler_stats> remote_stats_;
  std::unordered_map<std::string, std::vector<process_info>> remote_procs_;
  std::unordered_map<std::string, std::chrono::steady_clock::time_point> remote_last_seen_;

  // Counters
  mutable std::mutex stats_mu_;
  coordinator_stats stats_;
};

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_EXEC_COORDINATOR_H

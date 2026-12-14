/*
  Copyright 2026 The University of Texas at Austin

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#include <algorithm>
#include <cstring>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_membership.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/exec_coordinator.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_message.h>
#include <cvc/state/state_message_bus.h>
#include <sstream>
#include <stdexcept>

namespace cvc::state_exec {

// ===========================================================================
// Lightweight JSON helpers (no external dependency)
// ===========================================================================

namespace {

void jkv(std::ostringstream &os, const char *key, const std::string &val, bool &f) {
  if (!f)
    os << ',';
  // Escape basic special characters in val
  os << '"' << key << "\":\"";
  for (char c : val) {
    switch (c) {
    case '"':
      os << "\\\"";
      break;
    case '\\':
      os << "\\\\";
      break;
    case '\n':
      os << "\\n";
      break;
    case '\r':
      os << "\\r";
      break;
    case '\t':
      os << "\\t";
      break;
    default:
      os << c;
      break;
    }
  }
  os << '"';
  f = false;
}

void jkv(std::ostringstream &os, const char *key, int64_t val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << val;
  f = false;
}

void jkv(std::ostringstream &os, const char *key, uint64_t val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << val;
  f = false;
}

void jkv(std::ostringstream &os, const char *key, int val, bool &f) {
  jkv(os, key, static_cast<int64_t>(val), f);
}

void jkv(std::ostringstream &os, const char *key, double val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << val;
  f = false;
}

void jkv(std::ostringstream &os, const char *key, bool val, bool &f) {
  if (!f)
    os << ',';
  os << '"' << key << "\":" << (val ? "true" : "false");
  f = false;
}

bool xstr(const std::string &json, const char *key, std::string &out) {
  std::string needle = std::string("\"") + key + "\":\"";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  std::string result;
  for (size_t i = pos; i < json.size(); ++i) {
    if (json[i] == '\\' && i + 1 < json.size()) {
      ++i;
      switch (json[i]) {
      case '"':
        result += '"';
        break;
      case '\\':
        result += '\\';
        break;
      case 'n':
        result += '\n';
        break;
      case 'r':
        result += '\r';
        break;
      case 't':
        result += '\t';
        break;
      default:
        result += json[i];
        break;
      }
    } else if (json[i] == '"') {
      break;
    } else {
      result += json[i];
    }
  }
  out = std::move(result);
  return true;
}

bool xi64(const std::string &json, const char *key, int64_t &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  char *end = nullptr;
  out = std::strtoll(json.c_str() + pos, &end, 10);
  return end != json.c_str() + pos;
}

bool xu64(const std::string &json, const char *key, uint64_t &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  char *end = nullptr;
  out = std::strtoull(json.c_str() + pos, &end, 10);
  return end != json.c_str() + pos;
}

bool xint(const std::string &json, const char *key, int &out) {
  int64_t v = 0;
  if (!xi64(json, key, v))
    return false;
  out = static_cast<int>(v);
  return true;
}

bool xdbl(const std::string &json, const char *key, double &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  char *end = nullptr;
  out = std::strtod(json.c_str() + pos, &end);
  return end != json.c_str() + pos;
}

bool xbool(const std::string &json, const char *key, bool &out) {
  std::string needle = std::string("\"") + key + "\":";
  auto pos = json.find(needle);
  if (pos == std::string::npos)
    return false;
  pos += needle.size();
  while (pos < json.size() && json[pos] == ' ')
    ++pos;
  if (json.compare(pos, 4, "true") == 0) {
    out = true;
    return true;
  }
  if (json.compare(pos, 5, "false") == 0) {
    out = false;
    return true;
  }
  return false;
}

std::string make_path(const std::string &cluster_id, const std::string &suffix) {
  return std::string(PATH_EXEC_PREFIX) + "." + cluster_id + "." + suffix;
}

control_cmd control_of(control_cmd::kind what) {
  control_cmd cmd;
  cmd.what = what;
  return cmd;
}

} // anonymous namespace

// ===========================================================================
// Construction / destruction
// ===========================================================================

// S2c.5: a pool-attached coordinator's job groups (S2c.0: declared, not built yet).
struct exec_coordinator::pool_state {};

exec_coordinator::exec_coordinator() = default;

exec_coordinator::~exec_coordinator() {
  if (running_)
    stop();
  alive_.reset(); // what is still queued on the scheduler finds the coordinator gone
}

// S2c.0 stubs (S2c.5 builds them).
void exec_coordinator::attach_pool(cvc::app &app, int groups) {
  (void)app;
  (void)groups;
  throw std::logic_error("exec_coordinator::attach_pool: not built yet (S2c.5)");
}

bool exec_coordinator::service_jobs() { return false; }

void exec_coordinator::detach_pool() {}

bool exec_coordinator::pool_attached() const noexcept { return pool_ != nullptr; }

submit_result exec_coordinator::submit(const std::string &script, const execute_options &opts,
                                       job_group where) {
  (void)where;
  return submit(script, opts);
}

// ===========================================================================
// Wiring
// ===========================================================================

void exec_coordinator::attach_scheduler(scheduler *sched) { sched_ = sched; }

void exec_coordinator::attach_shard(cvc::state_cluster_shard *shard) { shard_ = shard; }

void exec_coordinator::attach_membership(cvc::state_cluster_membership *m) { membership_ = m; }

void exec_coordinator::attach_message_bus(cvc::state_message_bus *bus) { bus_ = bus; }

void exec_coordinator::set_resource_policy(const resource_policy &p) {
  std::lock_guard lk(remote_mu_);
  policy_ = p;
}

resource_policy exec_coordinator::policy_snapshot() const {
  std::lock_guard lk(remote_mu_);
  return policy_;
}

bool exec_coordinator::post_entry(std::function<void(exec_coordinator &, scheduler &)> body) {
  if (!sched_)
    return false;
  // Applied on the scheduler's thread between its steps. The entry holds the token weakly, never
  // a bare this: the scheduler may apply it, or drop it, after the coordinator is gone.
  control_cmd cmd = control_of(control_cmd::kind::query);
  cmd.query = [alive = std::weak_ptr<exec_coordinator *>(alive_), s = sched_,
               body = std::move(body)](scheduler_base &) {
    const std::shared_ptr<exec_coordinator *> self = alive.lock();
    if (!self)
      return;
    try {
      body(**self, *s);
    } catch (...) {
      // An entry must not throw (post_control): what a body lets escape (a send that failed) is
      // dropped, as the bus drops what a subscriber throws.
    }
  };
  return sched_->post_control(-1, std::move(cmd));
}

void exec_coordinator::set_config(const config &cfg) { cfg_ = cfg; }

void exec_coordinator::set_node_id(const std::string &id) { node_id_ = id; }

void exec_coordinator::set_cluster_id(const std::string &id) { cluster_id_ = id; }

// ===========================================================================
// Lifecycle
// ===========================================================================

void exec_coordinator::start() {
  if (running_)
    return;
  if (!bus_)
    throw std::runtime_error("exec_coordinator: message bus required");
  if (!sched_)
    throw std::runtime_error("exec_coordinator: scheduler required");

  // Subscribe to all state_exec messages
  std::string prefix = std::string(PATH_EXEC_PREFIX);
  bus_sub_id_ = bus_->subscribe(prefix, [this](const cvc::state_message &m) { on_message(m); });

  running_ = true;

  // If no leader known, start election. leader_mu_ is released first: the announcement goes
  // through the bus, which hands it to its subscribers with its own lock held, and a victory
  // delivered there (on this thread or another) takes leader_mu_ in accept_leader.
  bool no_leader;
  {
    std::lock_guard lk(leader_mu_);
    no_leader = leader_node_id_.empty();
  }
  if (no_leader)
    start_election();
}

void exec_coordinator::stop() {
  if (!running_)
    return;
  running_ = false;

  if (bus_ && bus_sub_id_) {
    bus_->unsubscribe(bus_sub_id_);
    bus_sub_id_ = 0;
  }

  is_leader_ = false;
  election_in_progress_ = false;
}

// ===========================================================================
// Election protocol (Step 28)
// ===========================================================================

std::string exec_coordinator::leader_node_id() const {
  std::lock_guard lk(leader_mu_);
  return leader_node_id_;
}

void exec_coordinator::request_election() { start_election(); }

void exec_coordinator::start_election() {
  // The start first: handle_heartbeat reads it only after it sees the election in progress.
  election_start_ticks_.store(std::chrono::steady_clock::now().time_since_epoch().count(),
                              std::memory_order_relaxed);
  election_in_progress_ = true;

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.elections_initiated;
  }

  // Send election announcement
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "type", std::string("election-start"), f);
  jkv(os, "node_id", node_id_, f);
  jkv(os, "priority", cfg_.election_priority, f);
  auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
  jkv(os, "timestamp", static_cast<int64_t>(ts), f);
  os << '}';

  send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());
}

void exec_coordinator::declare_victory() {
  {
    std::lock_guard lk(leader_mu_);
    leader_node_id_ = node_id_;
  }
  is_leader_ = true;
  election_in_progress_ = false;

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.elections_won;
  }

  // Broadcast victory
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "type", std::string("election-victory"), f);
  jkv(os, "node_id", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());
}

void exec_coordinator::accept_leader(const std::string &new_leader) {
  {
    std::lock_guard lk(leader_mu_);
    leader_node_id_ = new_leader;
  }
  is_leader_ = (new_leader == node_id_);
  election_in_progress_ = false;
}

void exec_coordinator::handle_election(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string type, sender;
  xstr(json, "type", type);
  xstr(json, "node_id", sender);

  if (type == "election-start") {
    if (sender == node_id_)
      return; // ignore own start messages

    int sender_pri = 0;
    xint(json, "priority", sender_pri);

    // Bully protocol: respond if we have higher priority or higher node_id
    bool we_win = (cfg_.election_priority > sender_pri) ||
                  (cfg_.election_priority == sender_pri && node_id_ > sender);

    if (we_win) {
      // Send alive (we're taking over)
      std::ostringstream os;
      os << '{';
      bool f = true;
      jkv(os, "type", std::string("election-alive"), f);
      jkv(os, "node_id", node_id_, f);
      jkv(os, "priority", cfg_.election_priority, f);
      os << '}';

      send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());

      // Start our own election
      if (!election_in_progress_) {
        start_election();
      }
    }
  } else if (type == "election-alive") {
    if (sender == node_id_)
      return; // ignore own alive messages

    int sender_pri = 0;
    xint(json, "priority", sender_pri);

    // A higher-priority node is alive — stand down
    bool they_win = (sender_pri > cfg_.election_priority) ||
                    (sender_pri == cfg_.election_priority && sender > node_id_);
    if (they_win) {
      election_in_progress_ = false;
    }
  } else if (type == "election-victory") {
    accept_leader(sender);
  }
}

void exec_coordinator::on_membership_event(int kind, const std::string &nid) {
  // kind: 0=joined, 1=suspect, 2=dead, 3=evicted
  if (kind >= 2) { // dead or evicted
    std::string current_leader;
    {
      std::lock_guard lk(leader_mu_);
      current_leader = leader_node_id_;
    }
    if (nid == current_leader) {
      // Leader died — trigger re-election
      start_election();
    }

    // Clean up remote state for dead node
    {
      std::lock_guard lk(remote_mu_);
      remote_stats_.erase(nid);
      remote_procs_.erase(nid);
      remote_last_seen_.erase(nid);
    }
  }
}

// ===========================================================================
// Heartbeat (Step 28)
// ===========================================================================

void exec_coordinator::emit_heartbeat() {
  if (!sched_)
    return;

  auto s = sched_->get_stats();
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "node_id", node_id_, f);
  jkv(os, "is_leader", is_leader_.load(), f);
  jkv(os, "stats", serialize_scheduler_stats(s), f);
  os << '}';

  send_message(make_path(cluster_id_, "heartbeat"), MIME_EXEC_HEARTBEAT, os.str());

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.heartbeats_sent;
  }
}

void exec_coordinator::handle_heartbeat(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string sender;
  xstr(json, "node_id", sender);
  if (sender == node_id_)
    return;

  scheduler_stats rs;
  std::string stats_json;
  xstr(json, "stats", stats_json);
  deserialize_scheduler_stats(stats_json, rs);

  {
    std::lock_guard lk(remote_mu_);
    remote_stats_[sender] = rs;
    remote_last_seen_[sender] = std::chrono::steady_clock::now();
  }

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.heartbeats_received;
  }

  // If election is in progress and we haven't heard a victory yet,
  // check if enough time has passed to declare ourselves winner
  if (election_in_progress_) {
    const std::chrono::steady_clock::time_point start{
        std::chrono::steady_clock::duration{election_start_ticks_.load(std::memory_order_relaxed)}};
    auto elapsed = std::chrono::steady_clock::now() - start;
    if (elapsed >= cfg_.election_timeout) {
      declare_victory();
    }
  }
}

// ===========================================================================
// Status broadcast (Step 31)
// ===========================================================================

void exec_coordinator::emit_status_broadcast() {
  if (!sched_)
    return;

  auto procs = sched_->list_processes();
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "node_id", node_id_, f);
  jkv(os, "processes", serialize_process_list(procs), f);
  jkv(os, "stats", serialize_scheduler_stats(sched_->get_stats()), f);
  os << '}';

  send_message(make_path(cluster_id_, "status"), MIME_EXEC_STATUS, os.str());

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.status_broadcasts;
  }
}

void exec_coordinator::handle_status(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string sender;
  xstr(json, "node_id", sender);
  if (sender == node_id_)
    return;

  std::vector<process_info> procs;
  std::string procs_json;
  if (xstr(json, "processes", procs_json)) {
    deserialize_process_list(procs_json, procs);
  }

  scheduler_stats rs;
  std::string stats_json;
  if (xstr(json, "stats", stats_json)) {
    deserialize_scheduler_stats(stats_json, rs);
  }

  {
    std::lock_guard lk(remote_mu_);
    remote_procs_[sender] = std::move(procs);
    remote_stats_[sender] = rs;
    remote_last_seen_[sender] = std::chrono::steady_clock::now();
  }
}

// ===========================================================================
// Process submission (Step 29)
// ===========================================================================

submit_result exec_coordinator::submit(const std::string &script, const execute_options &opts) {
  if (!sched_)
    return {-1, false, "no scheduler attached", ""};

  // If we're the leader (or no leader known), submit locally
  bool local = is_leader_ || leader_node_id().empty();
  if (local) {
    return submit_local(*sched_, script, opts);
  }

  // Forward to leader via message
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "action", std::string("submit"), f);
  jkv(os, "script", script, f);
  jkv(os, "name", opts.name, f);
  jkv(os, "priority", opts.priority, f);
  if (opts.priority_floor)
    jkv(os, "priority_floor", *opts.priority_floor, f);
  jkv(os, "uid", opts.uid, f);
  jkv(os, "gid", opts.gid, f);
  jkv(os, "max_steps", opts.max_steps, f);
  jkv(os, "max_time", opts.max_time, f);
  jkv(os, "max_memory", opts.max_memory, f);
  jkv(os, "max_messages", opts.max_messages, f);
  jkv(os, "reply_node", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "submit"), MIME_EXEC_SUBMIT, os.str());

  // For forwarded submissions, we return a pending result
  return {-1, true, "", leader_node_id()};
}

submit_result exec_coordinator::submit(const value_t &expr, const execute_options &opts) {
  if (!sched_)
    return {-1, false, "no scheduler attached", ""};

  bool local = is_leader_ || leader_node_id().empty();
  if (local) {
    return submit_local(*sched_, expr, opts);
  }

  // For remote submission of expressions, we'd need to serialize the
  // value_t. For now, convert to string representation.
  return {-1, false, "expression submission requires local leader", ""};
}

submit_result exec_coordinator::submit_local(scheduler &s, const std::string &script,
                                             const execute_options &opts) {
  // Validate against resource policy
  const resource_policy policy = policy_snapshot();
  process_limits req{opts.max_steps, opts.max_time, opts.max_memory, opts.max_messages};
  auto validated = validate_limits(policy, req);

  execute_options validated_opts = opts;
  validated_opts.max_steps = validated.max_steps;
  validated_opts.max_time = validated.max_time;
  validated_opts.max_memory = validated.max_memory;
  validated_opts.max_messages = validated.max_messages;
  apply_priority_floor(policy, validated_opts);

  // Check process count limit
  if (policy.max_processes > 0 && s.process_count() >= policy.max_processes) {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_rejected;
    return {-1, false, "max_processes limit reached", node_id_};
  }

  int pid = s.execute(script, validated_opts);

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_accepted;
  }

  return {pid, true, "", node_id_};
}

submit_result exec_coordinator::submit_local(scheduler &s, const value_t &expr,
                                             const execute_options &opts) {
  const resource_policy policy = policy_snapshot();
  process_limits req{opts.max_steps, opts.max_time, opts.max_memory, opts.max_messages};
  auto validated = validate_limits(policy, req);

  execute_options validated_opts = opts;
  validated_opts.max_steps = validated.max_steps;
  validated_opts.max_time = validated.max_time;
  validated_opts.max_memory = validated.max_memory;
  validated_opts.max_messages = validated.max_messages;
  apply_priority_floor(policy, validated_opts);

  if (policy.max_processes > 0 && s.process_count() >= policy.max_processes) {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_rejected;
    return {-1, false, "max_processes limit reached", node_id_};
  }

  int pid = s.execute(expr, validated_opts);

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.submissions_received;
    ++stats_.submissions_accepted;
  }

  return {pid, true, "", node_id_};
}

void exec_coordinator::apply_priority_floor(const resource_policy &policy, execute_options &opts) {
  if (!policy.priority_floor)
    return;
  // The policy's floor is a host's (docs/STATE_EXEC_LOCKS.md 7.2): the process gets it, or the
  // stricter floor it came with, and a better priority is clamped to it. The count is the record
  // (state_exec has no log of its own, gap G-5).
  const int floor =
      std::max(*policy.priority_floor, opts.priority_floor.value_or(*policy.priority_floor));
  opts.priority_floor = floor;
  opts.priority_floor_explicit = true;
  if (opts.priority < floor) {
    opts.priority = floor;
    std::lock_guard lk(stats_mu_);
    ++stats_.priority_clamped;
  }
}

void exec_coordinator::handle_submit(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string action;
  xstr(json, "action", action);

  if (action == "submit") {
    // Only the leader processes submissions
    if (!is_leader_)
      return;

    std::string script, name, uid, gid, reply_node;
    int priority = 0;
    uint64_t max_steps = 0, max_memory = 0, max_messages = 0;
    double max_time = 0.0;

    xstr(json, "script", script);
    xstr(json, "name", name);
    xstr(json, "uid", uid);
    xstr(json, "gid", gid);
    xstr(json, "reply_node", reply_node);
    xint(json, "priority", priority);
    xu64(json, "max_steps", max_steps);
    xdbl(json, "max_time", max_time);
    xu64(json, "max_memory", max_memory);
    xu64(json, "max_messages", max_messages);

    execute_options opts;
    opts.name = std::move(name);
    opts.priority = priority;
    int floor = 0;
    if (xint(json, "priority_floor", floor))
      opts.priority_floor = floor; // the submitter's; submit_local applies this node's policy too
    opts.uid = std::move(uid);
    opts.gid = std::move(gid);
    opts.max_steps = max_steps;
    opts.max_time = max_time;
    opts.max_memory = max_memory;
    opts.max_messages = max_messages;

    // A bus thread is not the scheduler's: the submission runs in a posted entry, between the
    // scheduler's steps, and answers the requesting node from there (td 4.12).
    std::string reply_path;
    if (!reply_node.empty())
      reply_path = make_path(cluster_id_, "submit.reply." + reply_node);
    post_entry([script = std::move(script), opts = std::move(opts),
                reply_path = std::move(reply_path)](exec_coordinator &self, scheduler &s) {
      submit_result result;
      try {
        result = self.submit_local(s, script, opts);
      } catch (const std::exception &e) {
        // An entry must not throw (post_control): a script execute refuses is a rejection.
        result = {-1, false, e.what(), self.node_id_};
        std::lock_guard lk(self.stats_mu_);
        ++self.stats_.submissions_received;
        ++self.stats_.submissions_rejected;
      }
      if (!reply_path.empty())
        self.send_submit_response(reply_path, result);
    });
  } else if (action == "submit-response") {
    // Response from leader — the requesting node can process this
    // (e.g., update a promise). Currently tracked via stats only.
  }
}

void exec_coordinator::send_submit_response(const std::string &reply_path,
                                            const submit_result &result) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "action", std::string("submit-response"), f);
  jkv(os, "pid", static_cast<int64_t>(result.pid), f);
  jkv(os, "accepted", result.accepted, f);
  jkv(os, "error", result.error, f);
  jkv(os, "node_id", result.node_id, f);
  os << '}';

  send_message(reply_path, MIME_EXEC_SUBMIT, os.str());
}

// ===========================================================================
// Process migration (Step 30)
// ===========================================================================

migrate_result exec_coordinator::migrate(int pid, const std::string &target_node_id) {
  if (!sched_)
    return {false, -1, target_node_id, "no scheduler"};
  if (target_node_id == node_id_)
    return {false, -1, target_node_id, "cannot migrate to self"};

  // The caller need not be the scheduler's thread: the rest runs there, in one posted entry, and
  // the result says only that the migration was requested (td 4.12).
  post_entry([pid, target_node_id](exec_coordinator &self, scheduler &s) {
    self.migrate_posted(s, pid, target_node_id);
  });
  return {true, -1, target_node_id, ""};
}

void exec_coordinator::migrate_posted(scheduler &s, int pid, const std::string &target_node_id) {
  // Pause the process: one that is gone, or neither ready nor running, fails the migration.
  if (!s.pause(pid)) {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
    return;
  }

  // Serialize it and send it to the target.
  bool sent = false;
  try {
    const std::string data = serialize_process_for_migration(s, pid);
    if (!data.empty()) {
      std::ostringstream os;
      os << '{';
      bool f = true;
      jkv(os, "action", std::string("migrate-request"), f);
      jkv(os, "source_node", node_id_, f);
      jkv(os, "source_pid", static_cast<int64_t>(pid), f);
      jkv(os, "process_data", data, f);
      os << '}';
      send_message(make_path(cluster_id_, "migrate." + target_node_id), MIME_EXEC_MIGRATE,
                   os.str());
      sent = true;
    }
  } catch (...) {
    // A send that throws (a shard's transport) fails the migration; an entry must not throw
    // (post_control).
  }
  if (!sent) {
    s.resume(pid); // the pause is undone: the process runs on here
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
    return;
  }
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_initiated;
  }

  // Kill the original process (migration is fire-and-forward): it is the target's now. A kill
  // that throws from its locks' release has killed it already. One that throws before killing it
  // is tried once more, and a process still alive then is left paused, never resumed, and
  // counted, rather than run here as well as on the target.
  for (int attempt = 0; attempt < 2; ++attempt) {
    try {
      s.kill(pid);
    } catch (...) {
      // an entry must not throw (post_control); whether it was killed is read below
    }
    const std::optional<process_info> pi = s.get_process_info(pid);
    if (!pi || is_finished(pi->status))
      return;
  }
  std::lock_guard lk(stats_mu_);
  ++stats_.migrations_kill_failed;
}

void exec_coordinator::handle_migrate(const cvc::state_message &msg) {
  // Only this node's: a coordinator subscribes to the whole prefix, so on a shared bus it also sees
  // the requests and acks addressed to other nodes, its own requests to them included.
  if (msg.path != make_path(cluster_id_, "migrate." + node_id_))
    return;

  const auto &json = msg.string_value;
  std::string action;
  xstr(json, "action", action);

  if (action == "migrate-request") {
    std::string source_node, process_data;
    int64_t source_pid = -1;
    xstr(json, "source_node", source_node);
    xi64(json, "source_pid", source_pid);
    xstr(json, "process_data", process_data);

    // The ingest makes a process: it runs in a posted entry, on the scheduler's thread (td 4.12).
    // A request reaches here on the bus's thread, or on the source's scheduler thread when both
    // nodes share one bus in a process; it is posted either way.
    post_entry([source_node = std::move(source_node), source_pid,
                process_data = std::move(process_data)](exec_coordinator &self, scheduler &s) {
      self.ingest_posted(s, source_node, source_pid, process_data);
    });
  } else if (action == "migrate-ack") {
    // Source receives ack — update stats.
    // Skip if we sent this ack ourselves (target == self).
    std::string target_node;
    xstr(json, "target_node", target_node);
    if (target_node == node_id_)
      return;

    bool success = false;
    xbool(json, "success", success);
    if (success) {
      std::lock_guard lk(stats_mu_);
      ++stats_.migrations_completed;
    } else {
      std::lock_guard lk(stats_mu_);
      ++stats_.migrations_failed;
    }
  }
}

void exec_coordinator::ingest_posted(scheduler &s, const std::string &source_node,
                                     int64_t source_pid, const std::string &process_data) {
  int new_pid = -1;
  try {
    new_pid = ingest_migrated_process(s, process_data);
  } catch (...) {
    new_pid = -1; // an entry must not throw (post_control): the source hears it failed
  }

  // Send ack back to source
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "action", std::string("migrate-ack"), f);
  jkv(os, "source_pid", source_pid, f);
  jkv(os, "new_pid", static_cast<int64_t>(new_pid), f);
  jkv(os, "target_node", node_id_, f);
  jkv(os, "success", new_pid >= 0, f);
  os << '}';

  send_message(make_path(cluster_id_, "migrate." + source_node), MIME_EXEC_MIGRATE, os.str());

  if (new_pid >= 0) {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_completed;
  } else {
    std::lock_guard lk(stats_mu_);
    ++stats_.migrations_failed;
  }
}

std::string exec_coordinator::serialize_process_for_migration(scheduler &s, int pid) {
  auto pi = s.get_process_info(pid);
  if (!pi)
    return {};

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "name", pi->name, f);
  jkv(os, "priority", pi->priority, f);
  // The floor goes with the base (docs/STATE_EXEC_LOCKS.md 7.2), and whether a host gave it; the
  // target applies its own policy's floor over it.
  if (const std::optional<priority_info> prio = s.get_priority(pid)) {
    jkv(os, "priority_floor", prio->floor, f);
    jkv(os, "priority_floor_explicit", prio->floor_explicit, f);
  }
  jkv(os, "uid", pi->uid, f);
  jkv(os, "gid", pi->gid, f);
  jkv(os, "max_memory", pi->max_memory, f);
  jkv(os, "max_time", pi->max_time, f);
  jkv(os, "max_messages", pi->max_messages, f);
  jkv(os, "parent_pid", pi->parent_pid, f);
  jkv(os, "step_count", pi->step_count, f);
  jkv(os, "elapsed_time", pi->elapsed_time, f);
  // Note: full evaluator state serialization would use
  // state_value_codec::encode_evaluator_state via state tree.
  // For the coordinator-level migration message, we include the
  // process metadata. Full state goes through a state tree subtree.
  os << '}';
  return os.str();
}

int exec_coordinator::ingest_migrated_process(scheduler &s, const std::string &data) {
  if (data.empty())
    return -1;

  std::string name, uid, gid;
  int priority = 0;
  uint64_t max_memory = 0, max_messages = 0;
  double max_time = 0.0;

  xstr(data, "name", name);
  xint(data, "priority", priority);
  xstr(data, "uid", uid);
  xstr(data, "gid", gid);
  xu64(data, "max_memory", max_memory);
  xdbl(data, "max_time", max_time);
  xu64(data, "max_messages", max_messages);

  // Create a new process with the migrated metadata.
  // The actual evaluator state would be reconstructed from the
  // state tree via state_value_codec::decode_evaluator_state.
  // For now, the migrated process starts with a no-op script
  // (the state tree carries the real evaluator state).
  execute_options opts;
  opts.name = name.empty() ? "migrated" : name;
  opts.priority = priority;
  int floor = 0;
  if (xint(data, "priority_floor", floor)) { // the source's (absent from one older than the floor)
    opts.priority_floor = floor;
    // A host's there stays a host's here; a floor no host gave (the submit priority's, or one the
    // process lowered itself from) stays one the process may come back to and that clamps only
    // as such a floor does. A source older than the flag sent a host's floor.
    bool floor_explicit = true;
    xbool(data, "priority_floor_explicit", floor_explicit);
    opts.priority_floor_explicit = floor_explicit;
  }
  // The target re-applies its own floor: no better base or floor than its policy allows (PR-11).
  apply_priority_floor(policy_snapshot(), opts);
  opts.uid = uid;
  opts.gid = gid;
  opts.max_memory = max_memory;
  opts.max_time = max_time;
  opts.max_messages = max_messages;

  // Submit a minimal process — in production, restoring the full
  // evaluator_state involves decode_evaluator_state from the tree
  int pid = s.execute(std::string("nil"), opts);
  return pid;
}

// ===========================================================================
// Cross-cluster observation (Step 31)
// ===========================================================================

std::vector<cluster_process_info> exec_coordinator::ps_all() const {
  std::vector<cluster_process_info> result;

  // Local processes
  if (sched_) {
    for (const auto &pi : sched_->list_processes()) {
      result.push_back({pi, node_id_});
    }
  }

  // Remote processes from status broadcasts
  {
    std::lock_guard lk(remote_mu_);
    for (const auto &[nid, procs] : remote_procs_) {
      for (const auto &pi : procs) {
        result.push_back({pi, nid});
      }
    }
  }

  return result;
}

cluster_exec_stats exec_coordinator::cluster_stats() const {
  cluster_exec_stats result;

  if (sched_) {
    result.local = sched_->get_stats();
    result.total_processes += result.local.total_processes;
    result.total_running += result.local.running;
  }

  {
    std::lock_guard lk(remote_mu_);
    for (const auto &[nid, rs] : remote_stats_) {
      result.per_node[nid] = rs;
      result.total_processes += rs.total_processes;
      result.total_running += rs.running;
    }
  }

  return result;
}

// ===========================================================================
// Admin controls (Step 32)
// ===========================================================================

bool exec_coordinator::admin_pause(int pid, const std::string &node_id) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  // Local operation: posted, not applied here, as admin_set_priority is (td 4.12)
  if (node_id.empty() || node_id == node_id_) {
    if (!sched_)
      return false;
    return sched_->post_control(pid, control_of(control_cmd::kind::pause));
  }

  // Remote: send control message
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("pause"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_resume(int pid, const std::string &node_id) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  if (node_id.empty() || node_id == node_id_) {
    if (!sched_)
      return false;
    return sched_->post_control(pid, control_of(control_cmd::kind::resume));
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("resume"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_kill(int pid, const std::string &node_id) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  if (node_id.empty() || node_id == node_id_) {
    if (!sched_)
      return false;
    return sched_->post_control(pid, control_of(control_cmd::kind::kill));
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("kill"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_set_priority(int pid, const std::string &node_id, int priority) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  if (node_id.empty() || node_id == node_id_) {
    if (!sched_)
      return false;
    // Posted, not applied here: the caller need not be the scheduler's thread (td B17).
    control_cmd cmd = control_of(control_cmd::kind::set_priority);
    cmd.value = priority;
    return sched_->post_control(pid, std::move(cmd));
  }

  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "command", std::string("set_priority"), f);
  jkv(os, "pid", static_cast<int64_t>(pid), f);
  jkv(os, "priority", priority, f);
  jkv(os, "from", node_id_, f);
  os << '}';

  send_message(make_path(cluster_id_, "control." + node_id), MIME_EXEC_CONTROL, os.str());
  return true;
}

bool exec_coordinator::admin_set_policy(const resource_policy &policy,
                                        const std::string &target_cluster) {
  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  // Apply locally
  set_resource_policy(policy);

  // Broadcast to cluster
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "from", node_id_, f);
  jkv(os, "policy", serialize_resource_policy(policy), f);
  os << '}';

  std::string cid = target_cluster.empty() ? cluster_id_ : target_cluster;
  send_message(make_path(cid, "policy"), MIME_EXEC_POLICY, os.str());
  return true;
}

bool exec_coordinator::admin_handoff(const std::string &target_node_id) {
  if (!is_leader_)
    return false;

  {
    std::lock_guard lk(stats_mu_);
    ++stats_.admin_commands;
  }

  // Announce handoff as a victory for the target
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "type", std::string("election-victory"), f);
  jkv(os, "node_id", target_node_id, f);
  os << '}';

  send_message(make_path(cluster_id_, "election"), MIME_EXEC_ELECTION, os.str());

  // Accept the new leader locally
  accept_leader(target_node_id);
  return true;
}

void exec_coordinator::handle_control(const cvc::state_message &msg) {
  // Only this node's: on a shared bus every coordinator sees every node's control messages, and a
  // pid names a process on each node.
  if (msg.path != make_path(cluster_id_, "control." + node_id_))
    return;

  const auto &json = msg.string_value;
  std::string command;
  xstr(json, "command", command);

  int pid = 0;
  {
    int64_t v = 0;
    xi64(json, "pid", v);
    pid = static_cast<int>(v);
  }

  if (!sched_)
    return;

  // A bus thread is not the scheduler's: every command is posted and applied between its steps
  // (post_control, td 4.12), fire and forget.
  control_cmd cmd;
  if (command == "pause") {
    cmd = control_of(control_cmd::kind::pause);
  } else if (command == "resume") {
    cmd = control_of(control_cmd::kind::resume);
  } else if (command == "kill") {
    cmd = control_of(control_cmd::kind::kill);
  } else if (command == "send_signal") {
    cmd = control_of(control_cmd::kind::signal);
    xstr(json, "signal", cmd.signal);
  } else if (command == "set_priority") {
    cmd = control_of(control_cmd::kind::set_priority);
    if (!xint(json, "priority", cmd.value))
      return; // no priority: ignored
  } else {
    return;
  }
  sched_->post_control(pid, std::move(cmd));
}

void exec_coordinator::handle_policy(const cvc::state_message &msg) {
  const auto &json = msg.string_value;
  std::string from;
  xstr(json, "from", from);
  if (from == node_id_)
    return;

  std::string policy_json;
  if (xstr(json, "policy", policy_json)) {
    resource_policy p;
    if (deserialize_resource_policy(policy_json, p)) {
      std::lock_guard lk(remote_mu_);
      policy_ = p;
    }
  }
}

// ===========================================================================
// Message dispatch
// ===========================================================================

void exec_coordinator::on_message(const cvc::state_message &msg) {
  if (!running_)
    return;

  const auto &ct = msg.content_type.empty() ? msg.effective_content_type() : msg.content_type;

  if (ct == MIME_EXEC_ELECTION) {
    handle_election(msg);
    return;
  }
  if (ct == MIME_EXEC_HEARTBEAT) {
    handle_heartbeat(msg);
    return;
  }
  if (ct == MIME_EXEC_SUBMIT) {
    handle_submit(msg);
    return;
  }
  if (ct == MIME_EXEC_MIGRATE) {
    handle_migrate(msg);
    return;
  }
  if (ct == MIME_EXEC_CONTROL) {
    handle_control(msg);
    return;
  }
  if (ct == MIME_EXEC_STATUS) {
    handle_status(msg);
    return;
  }
  if (ct == MIME_EXEC_POLICY) {
    handle_policy(msg);
    return;
  }
}

// ===========================================================================
// Stats
// ===========================================================================

coordinator_stats exec_coordinator::stats() const {
  std::lock_guard lk(stats_mu_);
  return stats_;
}

// ===========================================================================
// Message sending helper
// ===========================================================================

void exec_coordinator::send_message(const std::string &path, const std::string &content_type,
                                    const std::string &payload) {
  auto m = cvc::state_message::make_text(path, payload, content_type);
  m.cluster_id = cluster_id_;
  // Leave origin_node_id and message_id empty for fire-and-forget
  // (dedup bypass — both empty means every admit fires).
  // Node identity is carried inside the JSON payload.

  if (shard_) {
    // Shard will stamp origin_node_id from its local_node_id
    shard_->send_message(std::move(m));
  } else if (bus_) {
    bus_->admit(m);
  }
}

// ===========================================================================
// Serialization: scheduler_stats
// ===========================================================================

std::string exec_coordinator::serialize_scheduler_stats(const scheduler_stats &s) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "total_processes", s.total_processes, f);
  jkv(os, "running", s.running, f);
  jkv(os, "ready", s.ready, f);
  jkv(os, "paused", s.paused, f);
  jkv(os, "terminated", s.terminated, f);
  jkv(os, "killed", s.killed, f);
  jkv(os, "failed", s.failed, f);
  jkv(os, "total_steps", s.total_steps, f);
  os << '}';
  return os.str();
}

bool exec_coordinator::deserialize_scheduler_stats(const std::string &json, scheduler_stats &s) {
  if (json.empty())
    return false;
  xint(json, "total_processes", s.total_processes);
  xint(json, "running", s.running);
  xint(json, "ready", s.ready);
  xint(json, "paused", s.paused);
  xint(json, "terminated", s.terminated);
  xint(json, "killed", s.killed);
  xint(json, "failed", s.failed);
  xu64(json, "total_steps", s.total_steps);
  return true;
}

// ===========================================================================
// Serialization: process_info
// ===========================================================================

std::string exec_coordinator::serialize_process_info(const process_info &pi) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "pid", pi.pid, f);
  jkv(os, "name", pi.name, f);
  jkv(os, "status", std::string(to_string(pi.status)), f);
  jkv(os, "priority", pi.priority, f);
  jkv(os, "effective_priority", pi.effective_priority, f);
  jkv(os, "priority_floor", pi.priority_floor, f);
  jkv(os, "uid", pi.uid, f);
  jkv(os, "gid", pi.gid, f);
  jkv(os, "scope", pi.scope, f);
  jkv(os, "step_count", pi.step_count, f);
  jkv(os, "elapsed_time", pi.elapsed_time, f);
  jkv(os, "current_memory", pi.current_memory, f);
  jkv(os, "peak_memory", pi.peak_memory, f);
  jkv(os, "max_memory", pi.max_memory, f);
  jkv(os, "max_time", pi.max_time, f);
  jkv(os, "message_count", pi.message_count, f);
  jkv(os, "max_messages", pi.max_messages, f);
  jkv(os, "parent_pid", pi.parent_pid, f);
  jkv(os, "locks_held", static_cast<uint64_t>(pi.locks_held), f);
  if (pi.waiting_on)
    jkv(os, "waiting_on", *pi.waiting_on, f);
  os << '}';
  return os.str();
}

bool exec_coordinator::deserialize_process_info(const std::string &json, process_info &pi) {
  if (json.empty())
    return false;
  xint(json, "pid", pi.pid);
  xstr(json, "name", pi.name);
  std::string status_str;
  if (xstr(json, "status", status_str))
    pi.status = parse_process_status(status_str);
  xint(json, "priority", pi.priority);
  // A node from before priorities sends neither: no boost, and the floor reads as the priority.
  pi.effective_priority = pi.priority;
  pi.priority_floor = pi.priority;
  xint(json, "effective_priority", pi.effective_priority);
  xint(json, "priority_floor", pi.priority_floor);
  xstr(json, "uid", pi.uid);
  xstr(json, "gid", pi.gid);
  xstr(json, "scope", pi.scope); // "" from a node that sends none
  xu64(json, "step_count", pi.step_count);
  xdbl(json, "elapsed_time", pi.elapsed_time);
  xu64(json, "current_memory", pi.current_memory);
  xu64(json, "peak_memory", pi.peak_memory);
  xu64(json, "max_memory", pi.max_memory);
  xdbl(json, "max_time", pi.max_time);
  xu64(json, "message_count", pi.message_count);
  xu64(json, "max_messages", pi.max_messages);
  xint(json, "parent_pid", pi.parent_pid);
  uint64_t held = 0;
  if (xu64(json, "locks_held", held))
    pi.locks_held = static_cast<std::size_t>(held);
  std::string waiting;
  if (xstr(json, "waiting_on", waiting))
    pi.waiting_on = std::move(waiting);
  return true;
}

// ===========================================================================
// Serialization: process list (JSON array)
// ===========================================================================

std::string exec_coordinator::serialize_process_list(const std::vector<process_info> &procs) {
  std::ostringstream os;
  os << '[';
  for (size_t i = 0; i < procs.size(); ++i) {
    if (i > 0)
      os << ',';
    os << serialize_process_info(procs[i]);
  }
  os << ']';
  return os.str();
}

bool exec_coordinator::deserialize_process_list(const std::string &json,
                                                std::vector<process_info> &out) {
  out.clear();
  if (json.empty() || json[0] != '[')
    return false;

  // Simple parser: find each { ... } block
  size_t pos = 1;
  while (pos < json.size()) {
    auto start = json.find('{', pos);
    if (start == std::string::npos)
      break;

    // Find matching closing brace (handles nested braces), skipping the strings: a name or a
    // waiting_on ("msg <channel>", "lock /<key>") may hold either brace.
    int depth = 0;
    bool in_string = false;
    size_t end = start;
    for (; end < json.size(); ++end) {
      const char c = json[end];
      if (in_string) {
        if (c == '\\')
          ++end; // the escaped character
        else if (c == '"')
          in_string = false;
      } else if (c == '"') {
        in_string = true;
      } else if (c == '{') {
        ++depth;
      } else if (c == '}') {
        --depth;
        if (depth == 0)
          break;
      }
    }
    if (depth != 0)
      break;

    process_info pi{};
    if (deserialize_process_info(json.substr(start, end - start + 1), pi)) {
      out.push_back(pi);
    }
    pos = end + 1;
  }
  return true;
}

// ===========================================================================
// Serialization: resource_policy
// ===========================================================================

std::string exec_coordinator::serialize_resource_policy(const resource_policy &p) {
  std::ostringstream os;
  os << '{';
  bool f = true;
  jkv(os, "max_time_min", p.max_time_min, f);
  jkv(os, "max_time_max", p.max_time_max, f);
  jkv(os, "max_time_default", p.max_time_default, f);
  jkv(os, "max_memory_min", p.max_memory_min, f);
  jkv(os, "max_memory_max", p.max_memory_max, f);
  jkv(os, "max_memory_default", p.max_memory_default, f);
  jkv(os, "max_messages_min", p.max_messages_min, f);
  jkv(os, "max_messages_max", p.max_messages_max, f);
  jkv(os, "max_messages_default", p.max_messages_default, f);
  jkv(os, "max_steps_min", p.max_steps_min, f);
  jkv(os, "max_steps_max", p.max_steps_max, f);
  jkv(os, "max_steps_default", p.max_steps_default, f);
  jkv(os, "max_processes", p.max_processes, f);
  jkv(os, "max_total_memory", p.max_total_memory, f);
  jkv(os, "enforce", static_cast<int64_t>(static_cast<int>(p.enforce)), f);
  if (p.priority_floor)
    jkv(os, "priority_floor", *p.priority_floor, f);
  os << '}';
  return os.str();
}

bool exec_coordinator::deserialize_resource_policy(const std::string &json, resource_policy &p) {
  if (json.empty())
    return false;
  xdbl(json, "max_time_min", p.max_time_min);
  xdbl(json, "max_time_max", p.max_time_max);
  xdbl(json, "max_time_default", p.max_time_default);
  xu64(json, "max_memory_min", p.max_memory_min);
  xu64(json, "max_memory_max", p.max_memory_max);
  xu64(json, "max_memory_default", p.max_memory_default);
  xu64(json, "max_messages_min", p.max_messages_min);
  xu64(json, "max_messages_max", p.max_messages_max);
  xu64(json, "max_messages_default", p.max_messages_default);
  xu64(json, "max_steps_min", p.max_steps_min);
  xu64(json, "max_steps_max", p.max_steps_max);
  xu64(json, "max_steps_default", p.max_steps_default);
  xint(json, "max_processes", p.max_processes);
  xu64(json, "max_total_memory", p.max_total_memory);
  int enforce_int = 0;
  if (xint(json, "enforce", enforce_int))
    p.enforce = static_cast<resource_policy::mode>(enforce_int);
  int floor = 0;
  if (xint(json, "priority_floor", floor))
    p.priority_floor = floor;
  return true;
}

} // namespace cvc::state_exec

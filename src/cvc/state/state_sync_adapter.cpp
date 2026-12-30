/*
  Copyright 2025 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

#include <algorithm>
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_data_hydrator.h>
#include <cvc/state/state_distributed_admin.h>
#include <cvc/state/state_hybrid_time.h>
#include <cvc/state/state_sync_adapter.h>
#include <iterator>
#include <map>
#include <set>
#include <thread>
#include <unordered_set>
#include <utility>

namespace cvc {

namespace {

// One tombstone: the delete that left it (file-local, so the tables below export nothing).
struct tomb {
  state_mutation del;
};

// A tombstone's place in age order: its time, then its path.
struct tomb_age {
  std::uint64_t hlc = 0;
  std::string path;
  bool operator<(const tomb_age &o) const noexcept {
    return hlc != o.hlc ? hlc < o.hlc : path < o.path;
  }
};

// Whether PATH is TOP or below it (both canonical).
bool at_or_below(const std::string &path, const std::string &top) {
  return path.compare(0, top.size(), top) == 0 &&
         (path.size() == top.size() || path[top.size()] == state::SEPARATOR[0]);
}

} // namespace

// The tombstones, by path and by age. A tombstone's time is its delete's hlc_time (packed: wall
// milliseconds above 16 logical bits), which is also what its ttl is measured in.
struct state_sync_adapter::tombstone_table {
  mutable std::mutex mu;
  std::size_t max_entries = 4096;
  std::uint64_t ttl_ms = 10 * 60 * 1000;
  std::map<std::string, tomb> by_path;
  std::set<tomb_age> by_age;

  std::map<std::string, tomb>::iterator erase(std::map<std::string, tomb>::iterator it) {
    by_age.erase(tomb_age{it->second.del.hlc_time, it->first});
    return by_path.erase(it);
  }

  // Whether a tombstone at or above KEY (normalized) is at least as late as HLC.
  bool covers(const std::string &key, std::uint64_t hlc) const {
    for (std::size_t dot = key.find(state::SEPARATOR[0]);;
         dot = key.find(state::SEPARATOR[0], dot + 1)) {
      const auto it = by_path.find(dot == std::string::npos ? key : key.substr(0, dot));
      if (it != by_path.end() && it->second.del.hlc_time >= hlc)
        return true;
      if (dot == std::string::npos)
        return false;
    }
  }

  void record(const std::string &key, const state_mutation &m) {
    if (covers(key, m.hlc_time))
      return; // a delete as late as this one already took the subtree
    // This delete takes what is below it: the older tombstones there are covered by its own.
    const std::string below = key + state::SEPARATOR;
    for (auto it = by_path.lower_bound(below);
         it != by_path.end() && it->first.compare(0, below.size(), below) == 0;)
      it = it->second.del.hlc_time <= m.hlc_time ? erase(it) : std::next(it);
    const auto at = by_path.find(key);
    if (at != by_path.end())
      erase(at);
    tomb t;
    t.del = m;
    t.del.path = key;
    by_path.emplace(key, std::move(t));
    by_age.insert(tomb_age{m.hlc_time, key});
    prune();
  }

  // Past the cap, or older than the ttl before the newest: the oldest go.
  void prune() {
    if (by_age.empty())
      return;
    const std::uint64_t newest_ms = by_age.rbegin()->hlc >> 16;
    while (!by_age.empty() &&
           (by_path.size() > max_entries || (by_age.begin()->hlc >> 16) + ttl_ms < newest_ms)) {
      const auto it = by_path.find(by_age.begin()->path);
      if (it == by_path.end()) {
        by_age.erase(by_age.begin());
        continue;
      }
      erase(it);
    }
  }
};

// The app's suppressed threads, shared by every adapter on the app. A thread with a depth is
// either (a) applying a remote mutation to the app or (b) inside a suppression_scope on it. In
// either case, its changes to the app's state should not be journaled, because they are not
// "local user changes". Another app's adapters see their own app's threads only, so a remote
// apply on one app never hides a local change to another made on the same thread.
struct state_sync_adapter::suppression {
  static constexpr const char *app_slot = "cvc.state.sync-suppression";
  std::atomic<int> any{0}; // the depths' sum: 0 means no thread is suppressed (no lookup)
  std::mutex m;
  std::unordered_map<std::thread::id, int> depth;
  // The remote deletes being applied, each with its thread: from before its node is unlinked until
  // the last childChanged slot has heard of it (removal_guard).
  std::vector<std::pair<std::thread::id, std::string>> removals;

  void enter() {
    std::lock_guard<std::mutex> lk(m);
    ++depth[std::this_thread::get_id()];
    any.fetch_add(1, std::memory_order_relaxed);
  }
  void leave() {
    std::lock_guard<std::mutex> lk(m);
    const auto it = depth.find(std::this_thread::get_id());
    if (it == depth.end())
      return;
    if (--it->second == 0)
      depth.erase(it);
    any.fetch_sub(1, std::memory_order_relaxed);
  }
  // A thread's own entry is sequenced before its own check, so a zero `any` is exact for it.
  bool current() {
    if (any.load(std::memory_order_relaxed) == 0)
      return false;
    std::lock_guard<std::mutex> lk(m);
    return depth.count(std::this_thread::get_id()) != 0;
  }
  // Whether this thread is applying the remote delete of PATH itself. It is suppressed then.
  bool removing_here(const std::string &path) {
    if (any.load(std::memory_order_relaxed) == 0)
      return false;
    std::lock_guard<std::mutex> lk(m);
    const auto here = std::make_pair(std::this_thread::get_id(), path);
    return std::find(removals.begin(), removals.end(), here) != removals.end();
  }
  // Whether any thread is applying a remote delete at or above PATH.
  bool removing(const std::string &path) {
    std::lock_guard<std::mutex> lk(m);
    return std::any_of(removals.begin(), removals.end(),
                       [&](const auto &r) { return at_or_below(path, r.second); });
  }
};

struct state_sync_adapter::suppression_guard {
  explicit suppression_guard(suppression &sup) : s(sup) { s.enter(); }
  ~suppression_guard() { s.leave(); }
  suppression_guard(const suppression_guard &) = delete;
  suppression_guard &operator=(const suppression_guard &) = delete;
  suppression &s;
};

// Names the remote delete this thread applies, while it does.
struct state_sync_adapter::removal_guard {
  removal_guard(suppression &sup, const std::string &path) : s(sup) {
    std::lock_guard<std::mutex> lk(s.m);
    s.removals.emplace_back(std::this_thread::get_id(), path);
  }
  ~removal_guard() {
    std::lock_guard<std::mutex> lk(s.m);
    const auto it = std::find_if(s.removals.rbegin(), s.removals.rend(), [](const auto &r) {
      return r.first == std::this_thread::get_id();
    });
    s.removals.erase(std::next(it).base()); // the last this thread named: they nest
  }
  removal_guard(const removal_guard &) = delete;
  removal_guard &operator=(const removal_guard &) = delete;
  suppression &s;
};

// ---------------- suppression_scope ----------------

state_sync_adapter::suppression_scope::suppression_scope(state_sync_adapter &a) : _adapter(a) {
  _adapter._suppression.enter();
}

state_sync_adapter::suppression_scope::~suppression_scope() { _adapter._suppression.leave(); }

// ---------------- state_sync_adapter ----------------

state_sync_adapter::state_sync_adapter(app &ctx, std::string root_path, std::string local_node_id)
    : _ctx(ctx), _suppression(ctx.slot<suppression>()), _root_path(std::move(root_path)),
      _local_node_id(std::move(local_node_id)), _journal(_local_node_id), _router(),
      _tombstones(std::make_unique<tombstone_table>()), _attached(false), _local_count(0),
      _remote_count(0) {}

state_sync_adapter::~state_sync_adapter() { detach(); }

bool state_sync_adapter::is_attached() const noexcept {
  std::lock_guard<std::mutex> lk(_mutex);
  return _attached;
}

void state_sync_adapter::set_on_local_mutation(on_local_mutation_func cb) {
  std::lock_guard<std::mutex> lk(_mutex);
  _on_local = std::move(cb);
}

void state_sync_adapter::set_on_remote_applied(on_remote_applied_func cb) {
  std::lock_guard<std::mutex> lk(_mutex);
  _on_remote = std::move(cb);
}

std::size_t state_sync_adapter::observed_paths() const noexcept {
  std::lock_guard<std::mutex> lk(_mutex);
  return _connections.size();
}

std::uint64_t state_sync_adapter::local_mutation_count() const noexcept {
  return _local_count.load(std::memory_order_relaxed);
}

std::uint64_t state_sync_adapter::remote_mutation_count() const noexcept {
  return _remote_count.load(std::memory_order_relaxed);
}

std::uint64_t state_sync_adapter::forwarded_through_link_count() const noexcept {
  return _forwarded_through_link_count.load(std::memory_order_relaxed);
}

std::vector<state_subscription>
state_sync_adapter::subscriptions_for_path(const std::string &path) const {
  std::vector<state_subscription> direct = _router.subscriptions_for(path);

  // Expand `path` through every transparent link in the app's state
  // tree. For each link-side alias, also pull subscriptions covering
  // the aliased path. Dedupe by id so a subscription matching both
  // directly and via an alias is reported once.
  state &root = state::instance(_ctx);
  std::vector<std::string> aliases = state_distributed_admin::transparent_link_aliases(root, path);
  if (aliases.empty())
    return direct;

  std::vector<state_subscription> merged = std::move(direct);
  std::unordered_set<state_subscription_id> seen;
  seen.reserve(merged.size() + aliases.size());
  for (const auto &s : merged)
    seen.insert(s.id);

  std::uint64_t forwarded_added = 0;
  for (const std::string &alias : aliases) {
    auto extras = _router.subscriptions_for(alias);
    for (auto &s : extras) {
      if (seen.insert(s.id).second) {
        merged.push_back(std::move(s));
        ++forwarded_added;
      }
    }
  }
  if (forwarded_added > 0)
    _forwarded_through_link_count.fetch_add(forwarded_added, std::memory_order_relaxed);
  return merged;
}

bool state_sync_adapter::buried(const state_mutation &m) const {
  if (m.hlc_time == 0 || m.op == state_mutation_op::delete_subtree ||
      m.op == state_mutation_op::delegate_subtree || m.op == state_mutation_op::revoke_delegation)
    return false;
  std::lock_guard<std::mutex> lk(_tombstones->mu);
  if (_tombstones->by_path.empty())
    return false;
  return _tombstones->covers(state::normalize_path(m.path), m.hlc_time);
}

std::vector<state_mutation> state_sync_adapter::tombstones() const {
  std::lock_guard<std::mutex> lk(_tombstones->mu);
  std::vector<state_mutation> out;
  out.reserve(_tombstones->by_age.size());
  for (const tomb_age &a : _tombstones->by_age) {
    const auto it = _tombstones->by_path.find(a.path);
    if (it != _tombstones->by_path.end())
      out.push_back(it->second.del);
  }
  return out;
}

void state_sync_adapter::set_tombstone_limits(std::size_t max_entries,
                                              std::chrono::milliseconds ttl) {
  std::lock_guard<std::mutex> lk(_tombstones->mu);
  _tombstones->max_entries = max_entries;
  _tombstones->ttl_ms = ttl.count() > 0 ? static_cast<std::uint64_t>(ttl.count()) : 0;
  _tombstones->prune();
}

void state_sync_adapter::bury(const state_mutation &m) {
  if (m.hlc_time == 0)
    return;
  const std::string key = state::normalize_path(m.path);
  if (key.empty())
    return;
  std::lock_guard<std::mutex> lk(_tombstones->mu);
  _tombstones->record(key, m);
}

bool state_sync_adapter::current_thread_suppressed() const noexcept {
  return _suppression.current();
}

std::string state_sync_adapter::join_path(const std::string &parent, const std::string &child) {
  if (parent.empty())
    return child;
  if (child.empty())
    return parent;
  return parent + "." + child;
}

void state_sync_adapter::attach() {
  pin_vector chain; // let go after the lock (see connect_node)
  std::lock_guard<std::mutex> lk(_mutex);
  if (_attached)
    return;
  _attached = true;

  const state::state_ptr root = state::instance(_ctx).sharedChild(_root_path, &chain);
  // attach_node will recurse over existing children; new children
  // are caught lazily via the childChanged hook installed on each
  // observed node.
  // We must not call attach_node under our own lock because the
  // signal connections themselves are thread-safe but the recursive
  // walk may take state's internal locks. Release briefly.
  // For simplicity, do the walk under the lock - boost::signals2
  // connection registration is reentrant-safe enough for our use.
  attach_node(root, _root_path, chain);
}

void state_sync_adapter::detach() {
  std::unordered_map<std::string, connection_set> taken;
  {
    std::lock_guard<std::mutex> lk(_mutex);
    if (!_attached)
      return;
    _attached = false;
    taken.swap(_connections);
  }
  for (auto &kv : taken)
    kv.second.disconnect_all();
}

// By owner, not by address: the memory of a node that went may be the new one's.
bool state_sync_adapter::connection_set::on(const boost::shared_ptr<state> &n) const {
  return !node.owner_before(n) && !n.owner_before(node);
}

void state_sync_adapter::observe(const boost::shared_ptr<state> &s, const std::string &full_path) {
  const auto at = _connections.find(full_path);
  if (at == _connections.end()) {
    _connections.emplace(full_path, connect_node(s, full_path));
  } else if (!at->second.on(s)) { // the slots of a node that went, and was made again here
    at->second.disconnect_all();
    at->second = connect_node(s, full_path);
  }
}

void state_sync_adapter::attach_node(const boost::shared_ptr<state> &s,
                                     const std::string &full_path, pin_vector &holds) {
  observe(s, full_path);

  // state::children() returns full dotted paths for ALL descendants
  // recursively. Attach to each once; the recursion-via-attach_node
  // path is reserved for newly created descendants observed lazily
  // through childChanged.
  for (const std::string &child_full : s->children()) {
    // Looked up, never made: another thread may have deleted it since it was listed.
    if (const state::state_ptr child =
            state::instance(_ctx).findDescendantShared(child_full, &holds))
      observe(child, child_full);
  }
}

bool state_sync_adapter::drop_subtree(const std::string &full_path, bool gone, pin_vector &holds) {
  bool observed = false;
  for (auto it = _connections.begin(); it != _connections.end();) {
    if (at_or_below(it->first, full_path)) {
      if (!gone) {
        const state::state_ptr now = state::instance(_ctx).findDescendantShared(it->first, &holds);
        if (now && it->second.on(now)) {
          ++it;
          continue;
        }
      }
      it->second.disconnect_all();
      it = _connections.erase(it);
      observed = true;
    } else {
      ++it;
    }
  }
  return observed;
}

// The slots run on the writing thread, and another may be deleting what it writes: on a native
// transport a connection's reader thread applies its peer's mutations itself (apply_remote), while
// the host's frame, or a relay's loop, writes. So a slot finds its node by path with a pinned walk
// that makes nothing (findDescendantShared). It journals what the tree holds there now: nothing
// when a delete took the node after the write reached it, as the delete came last. (A creating
// lookup made the node again, empty, and sent that to the peers.)
//
// A lookup made by a writer after the delete does make the node again: its write is later than the
// delete, and replicates. The new node may be there before the delete's own childChanged has run,
// so each connection_set knows which node its slots are on: one on a node that went is replaced
// when the new node is first seen, and by the writer's signal, not by the delete's, whose thread
// would attach it unjournaled.
//
// A slot lets its pins go outside _mutex: the last one on a node runs its destroyed() slots, which
// may write. So a walk under it hands every hop to a pin_vector that outlives the lock.
state_sync_adapter::connection_set
state_sync_adapter::connect_node(const boost::shared_ptr<state> &observed,
                                 const std::string &full_path) {
  state &node = *observed;
  connection_set cs;
  cs.node = observed;
  std::string path_copy = full_path;

  cs.value_changed = node.valueChanged.connect([this, path_copy]() {
    if (!_attached || current_thread_suppressed())
      return;
    journal_value(path_copy);
  });

  // data() changes replicate as a set_data mutation carrying the codec-encoded payload. Skipped
  // silently when no codec registry is set or no codec is registered for the node's data() type
  // (value() + structure still replicate). Suppressed while applying a remote mutation.
  cs.data_changed = node.dataChanged.connect([this, path_copy]() {
    if (!_attached || current_thread_suppressed())
      return;
    journal_data(path_copy);
  });

  // Node metadata (comment / hidden / readOnly) replicates as dedicated mutations; apply_remote
  // mirrors each onto the peer node. No codec is involved. Suppressed while applying a remote
  // mutation so an applied change does not loop back into the journal. hidden/readOnly carry
  // "1"/"0" to match apply_remote's boolean decode.
  cs.comment_changed = node.commentChanged.connect([this, path_copy]() {
    if (!_attached || current_thread_suppressed())
      return;
    const state::state_ptr n = state::instance(_ctx).findDescendantShared(path_copy);
    if (!n)
      return; // deleted since
    state_mutation m;
    m.path = path_copy;
    m.op = state_mutation_op::set_comment;
    m.string_value = n->comment();
    state_mutation appended = _journal.append(m);
    _local_count.fetch_add(1, std::memory_order_relaxed);
    dispatch_local(appended);
  });

  cs.hidden_changed = node.hiddenChanged.connect([this, path_copy]() {
    if (!_attached || current_thread_suppressed())
      return;
    const state::state_ptr n = state::instance(_ctx).findDescendantShared(path_copy);
    if (!n)
      return; // deleted since
    state_mutation m;
    m.path = path_copy;
    m.op = state_mutation_op::set_hidden;
    m.string_value = n->hidden() ? "1" : "0";
    state_mutation appended = _journal.append(m);
    _local_count.fetch_add(1, std::memory_order_relaxed);
    dispatch_local(appended);
  });

  cs.read_only_changed = node.readOnlyChanged.connect([this, path_copy]() {
    if (!_attached || current_thread_suppressed())
      return;
    const state::state_ptr n = state::instance(_ctx).findDescendantShared(path_copy);
    if (!n)
      return; // deleted since
    state_mutation m;
    m.path = path_copy;
    m.op = state_mutation_op::set_read_only;
    m.string_value = n->readOnly() ? "1" : "0";
    state_mutation appended = _journal.append(m);
    _local_count.fetch_add(1, std::memory_order_relaxed);
    dispatch_local(appended);
  });

  // A property replicates as set_property: its key in type_name, its value in string_value
  // ("" removes it on the peer, as it did here).
  cs.property_changed = node.propertyChanged.connect([this, path_copy](const std::string &key) {
    if (!_attached || current_thread_suppressed())
      return;
    const state::state_ptr n = state::instance(_ctx).findDescendantShared(path_copy);
    if (!n)
      return; // deleted since
    state_mutation m;
    m.path = path_copy;
    m.op = state_mutation_op::set_property;
    m.type_name = key;
    m.string_value = n->property(key);
    state_mutation appended = _journal.append(m);
    _local_count.fetch_add(1, std::memory_order_relaxed);
    dispatch_local(appended);
  });

  // childChanged fires on the PARENT with the child's local name (not full name). Resolve to full
  // path and attach lazily. Takes _mutex because it mutates _connections from a signal thread.
  //
  // A node made by a write is first seen here, AFTER that write: its own valueChanged (or
  // dataChanged) fired before it had a slot, and only then did its ancestors' childChanged reach
  // this one. So a local write's content is journaled at that first sight, and the first write to
  // a fresh node replicates like the ones after it (a DSL (state-set) or (state-set-tree) cannot
  // touch() first, as set_replicated does). A remote apply's is not: it is suppressed, as above.
  // Nothing is journaled for a node with no content (created on the way to another, or a touch).
  //
  // childChanged fires for a removal too (state::removeChild: a (state-delete), a relay's
  // retraction or a remote delete): a child that is gone is never made again, and the slots on
  // its subtree go with it, so a node made at that path later is attached afresh. A local removal
  // is journaled as one delete_subtree (see Deletes in the header): the removal's childChanged
  // fires on every observed ancestor, and only the first finds the subtree's observers. A peer's
  // delete is journaled by no thread: not by the one that applies it (suppressed), and not by one
  // whose write to the node it took signals meanwhile, which leaves the observers to the first.
  cs.child_changed = node.childChanged.connect([this, path_copy](const std::string &child_name) {
    if (!_attached)
      return;
    const std::string child_full = join_path(path_copy, child_name);
    // Nearly always the node the slots are on. The pins here are let go after the lock.
    const state::state_ptr seen = state::instance(_ctx).findDescendantShared(child_full);
    pin_vector holds;
    state::state_ptr child;
    bool removed = false;
    {
      std::lock_guard<std::mutex> lk(_mutex);
      if (!_attached)
        return;
      const auto at = _connections.find(child_full);
      if (seen && at != _connections.end() && at->second.on(seen))
        return;
      // Again, now that no other slot attaches or drops; with the ancestors, as children() names
      // each node from the root down.
      child = state::instance(_ctx).findDescendantShared(child_full, &holds);
      if (_suppression.removing_here(child_full)) {
        drop_subtree(child_full, /*gone=*/!child, holds);
        return;
      }
      if (child) {
        attach_node(child, child_full, holds);
      } else {
        if (_suppression.removing(child_full))
          return;
        removed = drop_subtree(child_full, /*gone=*/true, holds);
        if (!removed)
          return;
      }
    }
    if (current_thread_suppressed())
      return;
    if (removed) {
      journal_delete(child_full);
      return;
    }
    if (!child->value().empty())
      journal_value(child_full);
    if (!child->dataTypeName().empty())
      journal_data(child_full);
  });

  return cs;
}

void state_sync_adapter::journal_value(const std::string &path) {
  const state::state_ptr n = state::instance(_ctx).findDescendantShared(path);
  if (!n)
    return; // deleted since the write
  state_mutation m;
  m.path = path;
  m.op = state_mutation_op::set_value;
  m.string_value = n->value();
  m.type_name = n->valueTypeName();
  state_mutation appended = _journal.append(m);
  _local_count.fetch_add(1, std::memory_order_relaxed);
  dispatch_local(appended);
}

void state_sync_adapter::journal_delete(const std::string &path) {
  state_mutation m;
  m.path = path;
  m.op = state_mutation_op::delete_subtree;
  if (_clock)
    m.hlc_time = _clock->now().packed(); // the delete's own time, for its tombstones
  state_mutation appended = _journal.append(m);
  bury(appended);
  _local_count.fetch_add(1, std::memory_order_relaxed);
  dispatch_local(appended);
}

void state_sync_adapter::journal_data(const std::string &path) {
  if (!_codecs)
    return;
  const state::state_ptr n = state::instance(_ctx).findDescendantShared(path);
  if (!n)
    return; // deleted since the write
  const std::string tn = n->dataTypeName();
  if (tn.empty())
    return;
  state_mutation m;
  m.path = path;
  m.op = state_mutation_op::set_data;
  m.type_name = tn;
  try {
    m.payload = state_payload::inline_data(_codecs->encode(tn, n->data()));
  } catch (const std::exception &) {
    return; // no codec registered for this data() type, or encode failed -> not replicated
  }
  state_mutation appended = _journal.append(m);
  _local_count.fetch_add(1, std::memory_order_relaxed);
  dispatch_local(appended);
}

void state_sync_adapter::dispatch_local(const state_mutation &m) {
  // No router lookup here until the router is dispatched to (phase 3): subscriptions_for_path
  // expands the path through every transparent link, which walks the whole app tree, and that was
  // milliseconds per mutation in a large app (a browser client's avatar turn, ten writes, took
  // 80 ms) for an answer nothing used.
  //
  // Fire the callback if set. Pull the function under lock then
  // invoke outside to avoid holding the mutex during user code.
  on_local_mutation_func cb;
  {
    std::lock_guard<std::mutex> lk(_mutex);
    cb = _on_local;
  }
  if (cb)
    cb(m);
}

bool state_sync_adapter::apply_remote(const state_mutation &m) {
  // Mark this thread as applying remote to this app, so the resulting state
  // signal does not feed back into the journal.
  suppression_guard guard(_suppression);
  // The node written (or the one a child is taken from) and its ancestors, which the change
  // signals: held, as another thread may delete any of them meanwhile.
  pin_vector chain;

  // A delete takes the subtree out of this tree: a peer's removal (journal_delete), a relay's
  // repeat of one this peer missed, or its retraction of what a read scope no longer lets this
  // peer read (state_transport::read_scope_retraction). The node is looked up, never made, and the
  // root is never deleted. A timed one leaves a tombstone.
  if (m.op == state_mutation_op::delete_subtree) {
    const std::string key = state::normalize_path(m.path);
    if (!key.empty()) {
      const std::size_t dot = key.rfind(state::SEPARATOR[0]);
      state &root = state::instance(_ctx);
      removal_guard removing(_suppression, key);
      if (dot == std::string::npos)
        root.removeChild(key);
      else if (const state::state_ptr parent =
                   root.findDescendantShared(key.substr(0, dot), &chain))
        parent->removeChild(key.substr(dot + 1));
    }
    bury(m);
    _remote_count.fetch_add(1, std::memory_order_relaxed);
    on_remote_applied_func cb;
    {
      std::lock_guard<std::mutex> lk(_mutex);
      cb = _on_remote;
    }
    if (cb)
      cb(m);
    return true;
  }

  // Made when missing. A native transport applies this on its connection's reader thread; in a
  // browser it comes on the page's own. A local delete meanwhile takes the write with the node, and
  // is journaled after it (its time is later than m's, which this shard's clock has merged).
  const state::state_ptr held = state::instance(_ctx).sharedChild(m.path, &chain);
  state &node = *held;
  switch (m.op) {
  case state_mutation_op::set_value:
    // Preserve the source value's declared type: value(const std::string&) stamps "std::string",
    // but the emit carried the real type (valueChanged sends m.type_name = n.valueTypeName()). A
    // typed write takes text and type together, so a change of type alone applies, and fires here
    // as it did at the source. We are under the suppression guard, so it does not re-journal.
    if (!m.type_name.empty())
      node.valueWithType(m.string_value, m.type_name);
    else
      node.value(m.string_value);
    break;
  case state_mutation_op::set_comment:
    node.comment(m.string_value);
    break;
  case state_mutation_op::set_hidden:
    node.hidden(m.string_value == "1" || m.string_value == "true");
    break;
  case state_mutation_op::set_read_only:
    node.readOnly(m.string_value == "1" || m.string_value == "true");
    break;
  case state_mutation_op::set_property:
    node.property(m.type_name, m.string_value);
    break;
  case state_mutation_op::touch:
    node.touch();
    break;
  case state_mutation_op::reset_node:
    node.reset();
    break;
  case state_mutation_op::set_data:
    // Decode the inline payload with the registered codec for its type and set node.data().
    // (We are inside the suppression_guard above, so the resulting dataChanged does not
    // loop back into the journal.) A missing codec or a decode failure leaves data() untouched and
    // is swallowed — value() and child structure still converge.
    if (_codecs && m.payload.kind == state_payload_kind::inline_bytes && !m.type_name.empty()) {
      try {
        node.data(_codecs->decode(m.type_name, m.payload.inline_bytes));
      } catch (const std::exception &) {
        // no codec for this type on this build, or decode failed: diagnostic hook goes here.
      }
    } else if (_hydrator && m.payload.kind == state_payload_kind::blob && !m.type_name.empty()) {
      // Large payload offloaded to the blob store on the sender. Hand the blob ref to the
      // hydrator, which loads/fetches the chunk manifest, decodes via the codec registry, and
      // installs the result on this node via node.data(). When the blob store already holds the
      // chunks (shared store, or an inproc/ipc fetch that completes inline) this runs to
      // completion synchronously on THIS thread, so the install stays inside the
      // suppression_guard above and does not re-enter the journal. When chunks must be
      // pulled asynchronously the hydrator returns `pending` and installs later off this thread;
      // re-checking shard conflict order on that late install is a follow-up for the async
      // (gRPC) transport path and is not yet exercised by the inproc/ipc transports.
      _hydrator->request(m.path, m.payload.blob.digest, m.type_name, &node);
    }
    break;
  case state_mutation_op::delete_subtree: // applied above
  case state_mutation_op::delegate_subtree:
  case state_mutation_op::revoke_delegation:
    // Phase 3 control-plane operations - intentionally ignored here.
    break;
  }

  _remote_count.fetch_add(1, std::memory_order_relaxed);

  on_remote_applied_func cb;
  {
    std::lock_guard<std::mutex> lk(_mutex);
    cb = _on_remote;
  }
  if (cb)
    cb(m);
  return true;
}

} // namespace cvc

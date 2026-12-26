/*
  Copyright 2012 The University of Texas at Austin

        Authors: Joe Rivera <transfix@ices.utexas.edu>
        Advisor: Chandrajit Bajaj <bajaj@cs.utexas.edu>

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.

  You should have received a copy of the GNU Lesser General Public
  License along with this library; if not, write to the Free Software
  Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
*/

#include <algorithm>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/container/small_vector.hpp>
#include <boost/current_function.hpp>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <boost/foreach.hpp>
#include <boost/format.hpp>
#include <boost/function.hpp>
#include <boost/property_tree/json_parser.hpp>
#include <boost/regex.hpp>
#include <cassert>
#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/state/state.h>
#include <cvc/state/state_cluster_shard.h>
#include <cvc/state/state_json.h>
#include <cvc/state/state_message.h>
#include <cvc/utility/utility.h>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <sstream>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cvc {

#ifdef USING_XMLRPC
// xmlrpc_server.cpp: watches the app's __system.xmlrpc, starting or stopping its XML-RPC server.
void xmlrpc_server_startup(app &ctx);
#endif

namespace detail {

// An app's on_startup() callbacks, with their ids (what a startup_connection names, from 1: 0 is
// a handle that never connected; never reused, so a stale handle names no later one). `started`
// once the app's root has been made and the callbacks taken to run: one registered after that
// runs at once.
struct state_startup_hooks {
  std::mutex m;
  std::size_t last_id = 0;
  bool started = false;
  std::vector<std::pair<std::size_t, state::app_init_func>> hooks;
};

} // namespace detail

namespace {

// The app's startup callbacks (app::slot), behind a shared_ptr so a startup_connection may outlive
// the app.
struct startup_hooks_slot {
  static constexpr const char *app_slot = "cvc.state.startup-hooks";
  std::shared_ptr<detail::state_startup_hooks> hooks =
      std::make_shared<detail::state_startup_hooks>();
};

// What every app's root gets when it is made, before the app's own callbacks.
void root_defaults(app &ctx, state &root) {
  using namespace boost::posix_time;
  root("__system.start").value(to_simple_string(microsec_clock::universal_time()));
#ifdef USING_XMLRPC
  xmlrpc_server_startup(ctx);
#else
  (void)ctx;
#endif
}

} // namespace

// ------------
// state::state
// ------------
// Purpose:
//   Constructor for a state object.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 02/20/2012 -- Joe R. -- Adding notifyXmlRpc slot.
// 03/02/2012 -- Joe R. -- Setting last mod to minimum date by default.
// 03/15/2012 -- Joe R. -- Added initialized flag.
// 03/30/2012 -- Joe R. -- Added hidden flag.
// 01/12/2014 -- Joe R. -- Removing notifyXmlRpc.
state::state(app &ctx, const std::string &n, const state *p)
    : _ctx(ctx), _name(n), _parent(p), _lastMod(boost::posix_time::min_date_time), _hidden(false),
      _readOnly(false), _initialized(false) {
  // Child changes reach the ancestors through emitChildChanged(), not a slot per node.
  _structure = p ? p->_structure : std::make_shared<std::atomic<std::uint64_t>>(0);
}

// -------------
// state::~state
// -------------
// Purpose:
//   Destructor.  Signals that this object has been destroyed, then destroys
//   its subtree.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
state::~state() {
  destroyed();
  // Destroy the subtree without recursing once per level (~state -> child map -> ~state would
  // overflow the stack on a deep tree). A child this node was the last owner of is taken out of
  // its map onto a heap stack, depth first, and released only once its own children are gone, so
  // every node still has its ancestors (its _parent chain, which a destroyed slot may walk) when it
  // dies. A child someone else still owns (a pin) keeps its subtree.
  struct pending {
    state_ptr node;
    bool opened;
  };
  std::vector<pending> stack;
  for (child_map::value_type &kv : _children)
    if (kv.second)
      stack.push_back({std::move(kv.second), false});
  _children.clear();
  while (!stack.empty()) {
    pending &top = stack.back();
    if (!top.opened && top.node.use_count() == 1) {
      top.opened = true;
      child_map kids;
      {
        boost::mutex::scoped_lock lock(top.node->_mutex);
        kids.swap(top.node->_children);
      }
      for (child_map::value_type &kv : kids) // may grow `stack`: `top` is not used after this
        if (kv.second)
          stack.push_back({std::move(kv.second), false});
      continue;
    }
    stack.pop_back(); // its children are gone (or someone else owns it): let it go
  }
}

// ------------------------------
// state::parentName / fullName
// ------------------------------
// One pass up the _parent chain, building the path once: not a call per level, each rebuilding
// the path above it (O(depth^2) characters, and a native frame per level).
std::string state::parentName() const {
  boost::container::small_vector<const std::string *, 32> names; // nearest first
  std::size_t len = 0;
  for (const state *p = _parent; p && !p->_name.empty(); p = p->_parent) {
    names.push_back(&p->_name);
    len += p->_name.size() + 1;
  }
  std::string out;
  out.reserve(len);
  for (std::size_t i = names.size(); i-- > 0;) {
    out += *names[i];
    if (i > 0)
      out += SEPARATOR;
  }
  return out;
}

std::string state::fullName() const {
  std::string out = parentName();
  if (!out.empty())
    out += SEPARATOR;
  out += _name;
  return out;
}

// -------------------------
// state::emitChildChanged
// -------------------------
// Each ancestor's path is a suffix of the one the highest ancestor with slots receives, so that
// one is built once and the others are cut from it. Ancestors without slots cost a pointer.
void state::emitChildChanged(const std::string &childname) const {
  boost::this_thread::interruption_point();
  boost::container::small_vector<const state *, 32> chain; // this node, then its ancestors
  std::size_t top = 0; // 1 + the index in `chain` of the highest node with slots; 0 if none
  for (const state *n = this; n; n = n->_parent) {
    chain.push_back(n);
    if (!n->childChanged.empty())
      top = chain.size();
  }
  if (top == 0)
    return;
  std::string path; // relative to chain[top - 1]
  {
    std::size_t len = childname.size();
    for (std::size_t j = 0; j + 1 < top; ++j)
      len += chain[j]->_name.size() + 1;
    path.reserve(len);
    for (std::size_t j = top - 1; j-- > 0;) {
      path += chain[j]->_name;
      path += SEPARATOR;
    }
    path += childname;
  }
  std::size_t offset = 0; // where chain[j]'s relative path starts in `path`
  for (std::size_t j = top; j-- > 0;) {
    if (!chain[j]->childChanged.empty())
      chain[j]->childChanged(offset == 0 ? path : path.substr(offset));
    if (j > 0)
      offset += chain[j - 1]->_name.size() + 1;
  }
}

// ------------------
// state::instancePtr
// ------------------
// ------------------
// state::instancePtr
// ------------------
// Purpose:
//   Returns a pointer to the root state object for the given app.
//   Stores it on the app's data map under "__state". Fires every
//   registered startup callback (nullary and per-app) exactly
//   once for this app the first time its root is created.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 01/12/2014 -- Joe R. -- Added startup function calls to do initialization based on cvcstate.
//                         Also moved xmlrpc server thread start elsewhere.
// 05/03/2026 -- Joe R. -- Per-app overload, decoupling state root from
//                         app::instance(). Legacy zero-arg form removed.
// 05/21/2026 -- Joe R. -- Removed singleton-flavored statics: process-wide
//                         _instanceMutex is now a per-app mutex via
//                         mutex_for_app(), and the once-per-process
//                         _startupFired flag is replaced by once-per-app
//                         firing keyed off the app data map.
// 09/08/2026 -- Joe R. -- Guard is now the app's own named mutex rather
//                         than a file-static map keyed by &app. That map
//                         was never pruned, so it grew for the life of the
//                         process and, because addresses get recycled, a
//                         freshly constructed app could silently inherit a
//                         dead app's mutex.
state::state_ptr state::instancePtr(app &ctx) {
  bool fire_startup = false;
  state_ptr ptr;
  {
    const std::string statekey("__state");
    // Per-app critical section around check-then-create on the app's data
    // map. The guard is the app's OWN mutex, so it is created and destroyed
    // with the app and two distinct apps never contend here. Hold the
    // mutex_ptr for as long as the lock: app::mutex() hands back a
    // shared_ptr, and the app owns the only other reference.
    mutex_ptr root_guard = ctx.mutex(statekey);
    boost::mutex::scoped_lock lock(*root_guard);
    try {
      ptr = ctx.data<state_ptr>(statekey);
    } catch (std::exception &) {
      // not yet present
    }
    if (!ptr) {
      ptr.reset(new state(ctx));
      ctx.data(statekey, ptr);
      fire_startup = true;
    }
  }

  if (fire_startup) {
    root_defaults(ctx, *ptr);
    // The app's callbacks, taken under their lock and run outside it. Marked started in the same
    // step, so each runs once: one registered later runs from on_startup().
    std::vector<app_init_func> run;
    {
      detail::state_startup_hooks &h = *ctx.slot<startup_hooks_slot>().hooks;
      std::lock_guard<std::mutex> lock(h.m);
      h.started = true;
      for (const auto &entry : h.hooks)
        run.push_back(entry.second);
    }
    for (app_init_func &f : run)
      f(ctx);
  }

  return ptr;
}

// ---------------
// state::instance
// ---------------
// Purpose:
//   Returns a reference to the root state object for the given app.
state &state::instance(app &ctx) { return *instancePtr(ctx); }

// ----------
// app::root
// ----------
// Purpose:
//   Defined here (not in app.cpp) because returning a state& requires
//   the full state definition. Routes through state::instance(app&)
//   so both spellings produce the same per-app root.
state &app::root() { return state::instance(*this); }

// --------------
// state::lastMod
// --------------
// Purpose:
//   Returns the time this object was last modified.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
boost::posix_time::ptime state::lastMod() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _lastMod;
}

// ------------
// state::value
// ------------
// Purpose:
//   Returns the string value of this object.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
std::string state::value() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _value;
}

// --------------------
// state::valueTypeName
// --------------------
// Purpose:
//   Returns the type of the value as a string.
// ---- Change History ----
// 03/31/2012 -- Joe R. -- Creation.
std::string state::valueTypeName() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _valueTypeName;
}

std::pair<std::string, std::string> state::valueAndTypeName() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return {_value, _valueTypeName};
}

// Set the declared value type directly, without touching the value or emitting a change signal
// (see the header). Replication's apply and snapshot resync write text and type together with
// valueWithType() instead, so a change of type alone reaches a peer's watchers.
void state::valueTypeName(const std::string &typeName) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  _valueTypeName = typeName;
}

// --------------
// state::comment
// --------------
// Purpose:
//   Returns the string comment for this object.
// ---- Change History ----
// 03/30/2012 -- Joe R. -- Creation.
std::string state::comment() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _comment;
}

// --------------
// state::comment
// --------------
// Purpose:
//   Sets a comment for this state object, useful at runtime for the user.
// ---- Change History ----
// 03/30/2012 -- Joe R. -- Creation.
state &state::comment(const std::string &c) {
  boost::this_thread::interruption_point();
  if (comment() == c)
    return *this; // do nothing if equal

  {
    boost::mutex::scoped_lock lock(_mutex);
    _comment = c;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _initialized = true;
  }

  commentChanged();
  if (parent())
    parent()->emitChildChanged(name());
  return *this;
}

// -------------
// state::hidden
// -------------
// Purpose:
//   Returns the hidden flag for this object.
// ---- Change History ----
// 03/30/2012 -- Joe R. -- Creation.
bool state::hidden() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _hidden;
}

// -------------
// state::hidden
// -------------
// Purpose:
//   Sets a hidden flag for this state object, useful to hide internal API
//   state objects that users shouldn't change.
// ---- Change History ----
// 03/30/2012 -- Joe R. -- Creation.
state &state::hidden(bool h) {
  boost::this_thread::interruption_point();
  if (hidden() == h)
    return *this; // do nothing if equal

  {
    boost::mutex::scoped_lock lock(_mutex);
    _hidden = h;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _initialized = true;
  }

  hiddenChanged();
  if (parent())
    parent()->emitChildChanged(name());
  return *this;
}

// ---------------
// state::property
// ---------------
// Purpose:
//   Named metadata on this node (see state.h): a key's value, "" when unset; and setting it,
//   "" removing it. Unlike the comment, a property does not initialize the node.
std::string state::property(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  const auto it = _properties.find(key);
  return it == _properties.end() ? std::string() : it->second;
}

state &state::property(const std::string &key, const std::string &value) {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_mutex);
    const auto it = _properties.find(key);
    if (value.empty()) {
      if (it == _properties.end())
        return *this; // nothing to remove
      _properties.erase(it);
    } else {
      if (it != _properties.end() && it->second == value)
        return *this; // do nothing if equal
      _properties[key] = value;
    }
    _lastMod = boost::posix_time::microsec_clock::universal_time();
  }
  propertyChanged(key);
  if (parent())
    parent()->emitChildChanged(name());
  return *this;
}

bool state::has_property(const std::string &key) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _properties.count(key) > 0;
}

std::vector<std::string> state::property_keys() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  std::vector<std::string> keys;
  keys.reserve(_properties.size());
  for (const auto &p : _properties)
    keys.push_back(p.first);
  return keys;
}

std::map<std::string, std::string> state::properties() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _properties;
}

// ---------------
// state::readOnly
// ---------------
// Purpose:
//   Returns the read-only flag for this state object.
// ---- Change History ----
// 12/30/2025 -- Joe R. -- Creation.
bool state::readOnly() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _readOnly;
}

// ---------------
// state::readOnly
// ---------------
// Purpose:
//   Sets a read-only flag for this state object. When set, attempts to
//   modify value or data will throw a read_only_error exception.
// ---- Change History ----
// 12/30/2025 -- Joe R. -- Creation.
state &state::readOnly(bool ro) {
  boost::this_thread::interruption_point();
  if (readOnly() == ro)
    return *this; // do nothing if equal

  {
    boost::mutex::scoped_lock lock(_mutex);
    _readOnly = ro;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _initialized = true;
  }

  readOnlyChanged();
  if (parent())
    parent()->emitChildChanged(name());
  return *this;
}

// -------------
// state::values
// -------------
// Purpose:
//   Returns a vector of strings if the value of the object
//   is comma separated.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
std::vector<std::string> state::values(bool unique) {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);

  using namespace std;
  using namespace boost;
  using namespace boost::algorithm;

  vector<string> vals;
  if (_value.empty())
    return vals;

  string valstr = _value;
  split(vals, valstr, is_any_of(","));
  BOOST_FOREACH (string &val, vals)
    trim(val);
  if (unique) {
    set<string> vals_set;
    copy(vals.begin(), vals.end(), inserter(vals_set, vals_set.begin()));
    vals.resize(vals_set.size());
    copy(vals_set.begin(), vals_set.end(), vals.begin());
  }
  return vals;
}

// ------------
// state::value
// ------------
// Purpose:
//   Sets the value of this object.  Returns a reference to this
//   to make it possible to add this to a chain of commands.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 03/15/2012 -- Joe R. -- Added initialized flag.
state &state::value(const std::string &v, bool setValueType) {
  if (!setValueType)
    return assignValue(v, nullptr, /*typeCounts=*/false);
  // A local, not a static: libcvc keeps no process-wide state, and the name fits the string's
  // own buffer, so this allocates nothing.
  const std::string string_type("std::string");
  return assignValue(v, &string_type, /*typeCounts=*/false);
}

// --------------------
// state::valueWithType
// --------------------
// Purpose:
//   A typed write: the value and its type name together, where a change of type alone is a
//   change (see the header).
state &state::valueWithType(const std::string &v, const std::string &typeName) {
  return assignValue(v, &typeName, /*typeCounts=*/true);
}

state &state::assignValue(const std::string &v, const std::string *type, bool typeCounts) {
  boost::this_thread::interruption_point();

  // One hold of the lock reads all the write depends on: whether it routes through a link, whether
  // the node is read-only, and whether `v` is its value already (a publisher's every-frame write
  // of an unchanged value then costs one lock and no copy). For a typed write, the value is the
  // text and its type name.
  bool route = false, read_only = false, equal = false;
  {
    boost::mutex::scoped_lock lock(_mutex);
    route = !_linkTarget.empty() && _linkMode == link_mode::transparent && _linkWritable;
    if (!route) {
      read_only = _readOnly;
      equal = _value == v && (!typeCounts || _valueTypeName == *type);
    }
  }

  // Phase 8: writes through a writable transparent link route to the
  // resolved target, when every link on the chain writes through (resolveWriteLink
  // throws otherwise). Opaque links and non-writable transparent links
  // accept writes on the link node itself (the historical default).
  if (route) {
    link_resolution r = resolveWriteLink();
    r.target->assignValue(v, type, typeCounts);
    return *this;
  }

  // Check if this state is read-only
  if (read_only) {
    throw read_only_error(
        boost::str(boost::format("Cannot modify read-only state: %1%") % fullName()));
  }

  if (equal)
    return *this; // do nothing if equal

  {
    boost::mutex::scoped_lock lock(_mutex);
    _value = v;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _initialized = true;
    _revision.fetch_add(1, std::memory_order_release);

    if (type)
      _valueTypeName = *type;

    // Notify any threads waiting for value
    _valueCondition.notify_all();
  }

  valueChanged();
  if (parent())
    parent()->emitChildChanged(name());
  return *this;
}

// ------------------------------------------------------------------
// state::compareAndSetValue, state::exchangeValue, state::updateValue
// ------------------------------------------------------------------
// Purpose:
//   Atomic single-node updates: the compare (or the computation) and the assignment under one
//   hold of the node's mutex (docs/STATE_EXEC_LOCKS.md, 4.4). See the header.
std::string state::atomicUpdate(
    const std::function<bool(const std::string &old, const std::string &old_type, std::string &out)>
        &next,
    const std::function<std::string(const std::string &, const std::string &)> *rule) {
  boost::this_thread::interruption_point();

  // The node a read through a transparent link sees (the DSL's state-get reads through any
  // resolvable transparent link). value(v) writes a non-writable transparent link's own node; an
  // atomic update refuses instead, so its compare and its write are always on the same node.
  link_resolution pin; // holds a link's target, and its ancestors, alive while it is written
  state *target = this;
  {
    link_mode mode_snapshot;
    bool writable_snapshot;
    bool is_link_snapshot;
    {
      boost::mutex::scoped_lock lock(_mutex);
      is_link_snapshot = !_linkTarget.empty();
      mode_snapshot = _linkMode;
      writable_snapshot = _linkWritable;
    }
    if (is_link_snapshot && mode_snapshot == link_mode::transparent) {
      if (!writable_snapshot)
        throw read_only_error(
            boost::str(boost::format("Cannot update through non-writable transparent link: %1%") %
                       fullName()));
      pin = resolveWriteLink();
      target = pin.target;
    }
  }

  std::string old;
  bool changed = false;
  {
    boost::mutex::scoped_lock lock(target->_mutex);
    if (target->_readOnly)
      throw read_only_error(
          boost::str(boost::format("Cannot modify read-only state: %1%") % target->fullName()));
    old = target->_value;
    std::string out;
    // An exception from next leaves the node as it was.
    if (next(old, target->_valueTypeName, out) && out != old) {
      // So does one from the rule: the type is decided before anything is written.
      std::string type = rule ? (*rule)(target->_valueTypeName, out) : std::string("std::string");
      target->_value = std::move(out);
      target->_lastMod = boost::posix_time::microsec_clock::universal_time();
      target->_initialized = true;
      target->_revision.fetch_add(1, std::memory_order_release);
      target->_valueTypeName = std::move(type);
      target->_valueCondition.notify_all();
      changed = true;
    }
  }

  if (changed) {
    target->valueChanged();
    if (target->parent())
      target->parent()->emitChildChanged(target->name());
  }
  return old;
}

// Without a rule, a changed value's type name becomes "std::string" (an empty rule means that).
bool state::compareAndSetValue(const std::string &expected, const std::string &desired) {
  return compareAndSetValue(expected, desired, value_type_rule());
}

std::string state::exchangeValue(const std::string &desired) {
  return exchangeValue(desired, value_type_rule());
}

std::string state::updateValue(const std::function<std::string(const std::string &)> &f) {
  return updateValue(f, value_type_rule());
}

bool state::compareAndSetValue(const std::string &expected, const std::string &desired,
                               const value_type_rule &rule) {
  return compareAndSetValue([&](const std::string &) { return expected; },
                            [&](const std::string &) { return desired; }, rule);
}

std::string state::exchangeValue(const std::string &desired, const value_type_rule &rule) {
  return exchangeValue([&](const std::string &) { return desired; }, rule);
}

bool state::compareAndSetValue(const value_form &expected, const value_form &desired,
                               const value_type_rule &rule) {
  bool matched = false;
  atomicUpdate(
      [&](const std::string &old, const std::string &type, std::string &out) {
        matched = old == expected(type);
        if (matched)
          out = desired(type);
        return matched;
      },
      rule ? &rule : nullptr);
  return matched;
}

std::string state::exchangeValue(const value_form &desired, const value_type_rule &rule) {
  return atomicUpdate(
      [&](const std::string &, const std::string &type, std::string &out) {
        out = desired(type);
        return true;
      },
      rule ? &rule : nullptr);
}

std::string state::updateValue(const std::function<std::string(const std::string &)> &f,
                               const value_type_rule &rule) {
  std::string result;
  atomicUpdate(
      [&](const std::string &old, const std::string &, std::string &out) {
        out = f(old);
        result = out;
        return true;
      },
      rule ? &rule : nullptr);
  return result;
}

// ------------
// state::touch
// ------------
// Purpose:
//   Triggers signals as if this state obj changed.
// ---- Change History ----
// 03/02/2012 -- Joe R. -- Creation.
void state::touch() {
  boost::this_thread::interruption_point();
  {
    boost::mutex::scoped_lock lock(_mutex);
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _revision.fetch_add(1, std::memory_order_release); // its signals fire as for a change
  }
  valueChanged();
  dataChanged();
  if (parent())
    parent()->emitChildChanged(name());
}

// ------------
// state::reset
// ------------
// Purpose:
//   Sets value and data to default state, and does the same for
//   all children.
// ---- Change History ----
// 03/16/2012 -- Joe R. -- Creation.
// 03/30/2012 -- Joe R. -- Resetting comment.
void state::reset(bool resetChildren, bool fireCallbacks) {
  boost::this_thread::interruption_point();
  // Clears a node's own fields. The caller holds its lock.
  const auto clear = [](state &n) {
    n._value = std::string();
    n._valueTypeName = std::string();
    n._data = boost::any();
    n._revision.fetch_add(1, std::memory_order_release);
    n._comment = std::string();
    n._properties.clear();
    n._hidden = false;
    n._initialized = false;
  };

  if (!resetChildren) {
    // NOT "reset everything but the children" -- this DESTROYS them.
    //
    // Nothing else owns a child: operator() hands out state&, never the
    // owning state_ptr, so dropping the map runs ~state over the whole
    // subtree and invalidates every reference a caller still holds:
    //
    //   state &s = root("a.b");
    //   root("a").reset(false);   // s dangles from here on
    //
    // A later operator()("a.b") therefore does not return the old node;
    // it silently creates a fresh, uninitialized one. That is exactly
    // what the reset(false) tests observe when they check initialized().
    // Only tests call this today. A caller that genuinely wants
    // detach-and-keep must be handed the state_ptrs rather than having
    // them dropped here.
    //
    // The map is taken out under the lock and dropped after it, so the subtree's destroyed()
    // slots do not run under this node's lock.
    child_map doomed;
    {
      boost::mutex::scoped_lock lock(_mutex);
      clear(*this);
      doomed.swap(_children);
    }
    if (!doomed.empty())
      structureChanged();
    doomed.clear();
    if (fireCallbacks)
      touch();
    return;
  }

  // The subtree in place, in the order the recursion had: a node is cleared before the nodes
  // under it and touched after them, a child's whole subtree before the next child's. With a heap
  // stack of levels, not a call per level, and no lock held while signaling: each node is cleared
  // and its children snapshotted under its own lock, released before going down. The recursion
  // held every ancestor's lock while touching, so a slot that read an ancestor or looked its node
  // up from the root (the sync adapter's do) deadlocked. Each level holds its node, so a touch's
  // ancestors stay alive even if something drops them from the tree meanwhile.
  struct level {
    state *node;
    state_ptr held; // null for this node: the caller holds it
    std::vector<state_ptr> kids;
    std::size_t next = 0;
  };
  const auto open = [&clear](state &n, state_ptr held) {
    level l{&n, std::move(held), {}, 0};
    boost::mutex::scoped_lock lock(n._mutex);
    clear(n);
    l.kids.reserve(n._children.size());
    for (const child_map::value_type &kv : n._children)
      if (kv.second)
        l.kids.push_back(kv.second);
    return l;
  };
  std::vector<level> stack;
  stack.push_back(open(*this, state_ptr()));
  while (!stack.empty()) {
    level &l = stack.back();
    if (l.next < l.kids.size()) {
      state_ptr kid = std::move(l.kids[l.next++]);
      boost::this_thread::interruption_point();
      state &k = *kid;
      stack.push_back(open(k, std::move(kid))); // invalidates `l`
      continue;
    }
    if (fireCallbacks)
      l.node->touch();
    stack.pop_back();
  }
}

// ------------
// state::ptree
// ------------
// Purpose:
//   Returns a property tree describing this state object
//   and it's children.  Only stores string values, not 'data'.
// ---- Change History ----
// 03/16/2012 -- Joe R. -- Creation.
boost::property_tree::ptree state::ptree() {
  using namespace boost;
  property_tree::ptree pt;

  boost::this_thread::interruption_point();

  // One level: an entry per node, keyed by its path relative to this node ("" for this node
  // itself), the paths operator() and ptree(pt) take, so ptree(ptree()) on any node gives back
  // its subtree and another node's ptree(pt) copies it there. Pre-order (children in name order),
  // holding the node's value -- or "" for a node other than this one with neither a value nor
  // children. For the root, relative paths are full names, as they always were. boost's ptree and
  // its JSON writer and parser recurse once per nesting level, so with one level, building this,
  // copying and destroying it don't recurse once per state level. The walk is
  // state_subtree_cursor's, which json() and state_exec's state-json share.
  state_subtree_cursor cursor(*this);
  std::string path, value;
  for (;;) {
    const state_subtree_cursor::visit v = cursor.next(path, value);
    if (v == state_subtree_cursor::visit::done)
      break;
    if (v == state_subtree_cursor::visit::listed)
      pt.push_back(property_tree::ptree::value_type(path, property_tree::ptree(value)));
  }
  return pt;
}

// ------------
// state::ptree
// ------------
// Purpose:
//  Sets this state object and its children based on an incoming
//  property tree.
// ---- Change History ----
// 03/16/2012 -- Joe R. -- Creation.
namespace {
// Deserialize helper. state::ptree() (the serializer above) keys every node by
// its dotted path relative to the node it was called on, and this sets each value
// at its key relative to `root`, the node it is called on, so the two round-trip
// on any node. Older versions keyed by the FULL path from the root (the same keys,
// for a document of the root) and NESTED the subtrees, so in documents written
// before, a node's value and its descendants live one or more levels deep. An
// older loop here set only the top-level entries and dropped every nested child,
// so json()/restore()/from_json round-trips silently lost the whole subtree (only
// the shallowest nodes survived). Because every key is a whole path, one walk over
// every entry at every level restores either form: for each entry that carries a
// scalar value, set it at its key from `root`. Pre-order, with a heap stack of
// positions rather than a call per nesting level.
void apply_state_ptree(cvc::state &root, const boost::property_tree::ptree &pt) {
  using ptree = boost::property_tree::ptree;
  std::vector<std::pair<ptree::const_iterator, ptree::const_iterator>> stack;
  stack.emplace_back(pt.begin(), pt.end());
  while (!stack.empty()) {
    std::pair<ptree::const_iterator, ptree::const_iterator> &at = stack.back();
    if (at.first == at.second) {
      stack.pop_back();
      continue;
    }
    const ptree::value_type &v = *at.first++;
    std::string own = v.second.get_value<std::string>();
    if (!own.empty())
      root(v.first).value(own);
    if (!v.second.empty())
      stack.emplace_back(v.second.begin(), v.second.end()); // invalidates `at`
  }
}
} // namespace

void state::ptree(const boost::property_tree::ptree &pt) { apply_state_ptree(*this, pt); }

// -----------
// state::json
// -----------
// Purpose:
//  Returns a json string version of the property map.
// ---- Change History ----
// 01/12/2014 -- Joe R. -- Creation.
// The text write_json(ptree()) writes, then the typed values' type names (state_json.h), from
// state_json_writer (state_exec's state-json runs the same writer a slice at a time).
std::string state::json() {
  state_json_writer w(*this);
  w.step(0);
  return w.take();
}

// -----------
// state::json
// -----------
// Purpose:
//  Sets this state object and its children based on an incoming json.
// ---- Change History ----
// 01/13/2014 -- Joe R. -- Creation.
// What read_json() and ptree(pt) did, from state_json_reader (state_exec's state-from-json runs
// the same reader a slice at a time): the document is checked whole first, so a malformed one
// sets nothing, and its nesting costs no native stack.
void state::json(const std::string &j) {
  state_json_reader r(*this, j);
  r.step(0);
}

// -----------
// state::save
// -----------
// Purpose:
//  Saves this state object and its children to the specified filename.
// ---- Change History ----
// 03/16/2012 -- Joe R. -- Creation.
// 01/12/2014 -- Joe R. -- Forcing json.
// The file write_json(filename, ptree()) wrote: the same text, through a text-mode stream, and
// the same errors.
void state::save(const std::string &filename) {
  using boost::property_tree::json_parser::json_parser_error;
  state_json_writer w(*this);
  w.step(0);
  std::ofstream out(filename.c_str());
  if (!out)
    BOOST_PROPERTY_TREE_THROW(json_parser_error("cannot open file", filename, 0));
  out << w.text() << std::flush;
  if (!out.good())
    BOOST_PROPERTY_TREE_THROW(json_parser_error("write error", filename, 0));
}

// --------------
// state::restore
// --------------
// Purpose:
//  Restores this state object and its children from the specified filename.
// ---- Change History ----
// 03/16/2012 -- Joe R. -- Creation.
// 01/12/2014 -- Joe R. -- Forcing json.
// read_json(filename, pt) then ptree(pt): a text-mode stream, the same errors, and the reader
// json(j) uses.
void state::restore(const std::string &filename) {
  using boost::property_tree::json_parser::json_parser_error;
  std::ifstream in(filename.c_str());
  if (!in)
    BOOST_PROPERTY_TREE_THROW(json_parser_error("cannot open file", filename, 0));
  const std::string doc((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  state_json_reader r(*this, doc, filename);
  r.step(0);
}

// ---------------
// state::traverse
// ---------------
// Purpose:
//  Traverses the state tree, calling func for this and each child.
//  Use 're' to filter what children get visited.
// ---- Change History ----
// 03/16/2012 -- Joe R. -- Creation.
// 04/15/2012 -- Joe R. -- Triggering enter/exit signals.
void state::traverse(traversal_unary_func func, const std::string &re) {
  boost::this_thread::interruption_point();
  boost::regex expression;
  bool valid = true;
  if (!re.empty()) {
    try {
      expression = boost::regex(re.c_str());
    } catch (boost::bad_expression &) {
      _ctx.log(
          2, boost::str(boost::format("%s :: invalid regex '%s'\n") % BOOST_CURRENT_FUNCTION % re));
      valid = false; // as children() does: nothing under this node matches
    }
  }

  // Each node once, in pre-order (children in name order): this node, then each descendant whose
  // full name matches `re` (every one when it is empty). A visit fires the node's traverseEnter,
  // calls func with its full name, visits what is under it, then fires its traverseExit, so a
  // visited node's enter/exit pair encloses those of the visited nodes below it. A node that
  // does not match is not visited, but the nodes under it still are.
  //
  // This used to traverse() every descendant children() listed, each of which did the same, so
  // a node was visited once for every ancestor in the walk (2^(d-1) times d levels down a
  // chain), one native call per level. Now a heap stack of levels. A node's children are
  // snapshotted under its own lock once func has seen it, as children() was called after func,
  // and are held: the walk never finds a node again by name, which recreated one removed
  // meanwhile, and each level keeps its node, so a visited node's ancestors outlive its visit.
  struct level {
    state *node;
    state_ptr held;                                      // null for this node: the caller holds it
    bool visited;                                        // fire traverseExit when the level closes
    std::vector<std::pair<state_ptr, std::string>> kids; // with their full names
    std::size_t next = 0;
  };
  const auto open = [](state &n, const std::string &n_full, state_ptr held, bool visited) {
    level l{&n, std::move(held), visited, {}, 0};
    const std::string &base = n._name.empty() ? std::string() : n_full;
    boost::mutex::scoped_lock lock(n._mutex);
    l.kids.reserve(n._children.size());
    for (const child_map::value_type &kv : n._children)
      if (kv.second)
        l.kids.emplace_back(kv.second, base.empty() ? kv.first : base + SEPARATOR + kv.first);
    return l;
  };

  const std::string full = fullName();
  traverseEnter();
  func(full);
  if (!valid) {
    traverseExit();
    return;
  }
  std::vector<level> stack;
  stack.push_back(open(*this, full, state_ptr(), true));
  while (!stack.empty()) {
    level &l = stack.back();
    if (l.next == l.kids.size()) {
      if (l.visited)
        l.node->traverseExit();
      stack.pop_back();
      continue;
    }
    std::pair<state_ptr, std::string> kid = std::move(l.kids[l.next++]);
    boost::this_thread::interruption_point();
    state &k = *kid.first;
    const bool visit = re.empty() || boost::regex_match(kid.second, expression);
    if (visit) {
      k.traverseEnter();
      func(kid.second);
    }
    stack.push_back(open(k, kid.second, std::move(kid.first), visit)); // invalidates `l`
  }
}

// -----------
// state::data
// -----------
// Purpose:
//   Returns the data of this object.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
boost::any state::data() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _data;
}

// -----------
// state::data
// -----------
// Purpose:
//   Sets this object's data.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 03/15/2012 -- Joe R. -- Added initialized flag.
// 04/20/2012 -- Joe R. -- Returning reference to this.
state &state::data(const boost::any &d) {
  boost::this_thread::interruption_point();

  // Phase 8: writes through a writable transparent link route to the
  // resolved target, mirroring state::value(const std::string&, bool).
  // Opaque links and non-writable transparent links accept writes on the
  // link node itself (the historical default). resolveLink() locks each
  // node internally, so snapshot the link record under _mutex and RELEASE
  // the lock before calling it.
  {
    link_mode mode_snapshot;
    bool writable_snapshot;
    bool is_link_snapshot;
    {
      boost::mutex::scoped_lock lock(_mutex);
      is_link_snapshot = !_linkTarget.empty();
      mode_snapshot = _linkMode;
      writable_snapshot = _linkWritable;
    }
    if (is_link_snapshot && mode_snapshot == link_mode::transparent && writable_snapshot) {
      link_resolution r = resolveWriteLink();
      r.target->data(d);
      return *this;
    }
  }

  // Check if this state is read-only
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_readOnly) {
      throw read_only_error(
          boost::str(boost::format("Cannot modify read-only state: %1%") % fullName()));
    }
  }

  {
    boost::mutex::scoped_lock lock(_mutex);
    _data = d;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
    _initialized = true;
    _revision.fetch_add(1, std::memory_order_release);

    // Notify any threads waiting for data
    _dataCondition.notify_all();
  }
  dataChanged();
  if (parent())
    parent()->emitChildChanged(name());
  return *this;
}

// -------------------
// state::dataTypeName
// -------------------
// Purpose:
//   Returns a string representing the type of the data.
// ---- Change History ----
// 03/31/2012 -- Joe R. -- Creation.
std::string state::dataTypeName() { return _ctx.dataTypeName(data()); }

// ----------------
// State path keys
// ----------------
// Every path walk below reads a path the same way: split on SEPARATOR, trim each segment, drop the
// empty ones. normalize_state_path() spells that out as a string; for_each_state_key() hands the
// keys to a walk one at a time.
// ----------------

namespace {

// Normalize a state path: trim, drop leading/trailing/duplicate
// SEPARATORs, return the canonical dot-separated form. Empty
// string means "the root".
std::string normalize_state_path_slow(const std::string &p) {
  using namespace boost::algorithm;
  std::string s = p;
  trim(s);
  std::vector<std::string> keys;
  split(keys, s, is_any_of(state::SEPARATOR));
  std::vector<std::string> kept;
  kept.reserve(keys.size());
  for (auto &k : keys) {
    trim(k);
    if (!k.empty())
      kept.push_back(k);
  }
  return join(kept, state::SEPARATOR);
}

// True for a byte no locale counts as whitespace, so boost::trim never strips it: printable ASCII
// other than the space. Controls, the space and bytes >= 0x80 go to the locale-aware slow path.
bool plain_edge(char c) { return c > ' ' && c < '\x7f'; }

// True when normalize_state_path(p) == p, so there is nothing to trim or drop: every segment is
// non-empty and begins and ends on a plain byte. "" (the root) qualifies.
bool canonical_state_path(std::string_view p) {
  if (p.empty())
    return true;
  for (std::size_t b = 0;;) {
    const std::size_t e = std::min(p.find_first_of(state::SEPARATOR, b), p.size());
    if (e == b || !plain_edge(p[b]) || !plain_edge(p[e - 1]))
      return false;
    if (e == p.size())
      return true;
    b = e + 1;
  }
}

std::string normalize_state_path(const std::string &p) {
  return canonical_state_path(p) ? p : normalize_state_path_slow(p);
}

// Calls visit(key) for each key of `path`, in order, until visit returns false; returns false iff
// it stopped early. A canonical path (what callers nearly always pass) is walked in place. Any
// other is normalized first, so messy input keeps its meaning. This replaced a split, a
// locale-aware trim and a join per call, then a second split and trim: a 7-segment findDescendant
// went from ~3.6 us to ~0.3 us (native Release, MSVC). `key` is one buffer reused for every hop.
template <class Visit> bool for_each_state_key(const std::string &path, Visit &&visit) {
  std::string normalized;
  std::string_view rest(path);
  if (!canonical_state_path(rest)) {
    normalized = normalize_state_path_slow(path);
    rest = normalized;
  }
  std::string key;
  while (!rest.empty()) {
    const std::size_t e = std::min(rest.find_first_of(state::SEPARATOR), rest.size());
    key.assign(rest.data(), e);
    if (!visit(std::as_const(key)))
      return false;
    rest.remove_prefix(e == rest.size() ? e : e + 1);
  }
  return true;
}

// The hops a link-aware walk holds until it ends (td 4.8): a link hop's resolveLink() reads the
// link node's fullName(), which walks the hops above it. They go to the caller's `pins` when it
// wants them, else to a stack here. The last one pushed is always where the walk stands.
class hop_holds {
public:
  explicit hop_holds(std::vector<state::state_ptr> *pins) : pins_(pins) {}
  ~hop_holds() {
    while (!own_.empty()) // leaf first, as pin_vector
      own_.pop_back();
  }
  hop_holds(const hop_holds &) = delete;
  hop_holds &operator=(const hop_holds &) = delete;

  state *push(state::state_ptr p) {
    state *n = p.get();
    if (pins_)
      pins_->push_back(std::move(p));
    else
      own_.push_back(std::move(p));
    ++pushed_;
    return n;
  }

  // A resolved link: its target's chain (the app root's child .. target), then the target itself
  // unless the chain ends at it (a link to the root has no chain). Returns the target.
  state *link(state::link_resolution &&r) {
    const bool chain_ends_at_target =
        !r.target_pins.empty() && r.target_pins.back().get() == r.target;
    for (state::state_ptr &p : r.target_pins)
      push(std::move(p));
    return chain_ends_at_target ? r.target : push(std::move(r.target_owned));
  }

  // Where the walk stands, owned: the last hop, or `start` when it never left it. Every live node
  // is owned by a shared_ptr (the constructor is protected: the root is its app's, a child its
  // parent's), so only a node already in its destructor has no shared_from_this().
  state::state_ptr result(state &start) {
    if (pushed_ == 0) {
      assert(!start.weak_from_this().expired() && "a pinned walk from a node being destroyed");
      return start.shared_from_this();
    }
    return pins_ ? pins_->back() : std::move(own_.back());
  }

private:
  std::vector<state::state_ptr> *pins_;
  boost::container::small_vector<state::state_ptr, 16> own_;
  std::size_t pushed_ = 0;
};

} // namespace

// -----------------
// state::operator()
// -----------------
// Purpose:
//   Used for child object lookups.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 03/15/2012 -- Joe R. -- Added initialized flag.
state &state::operator()(const std::string &childname) {
  boost::this_thread::interruption_point();

  // One hop per key, creating what is missing. Each create-or-get is atomic under that node's
  // own lock, released before the next hop (holding it for the whole descent once serialized
  // every lookup on the root's mutex), and each hop is held as a state_ptr, so a concurrent
  // reset(false) dropping it from its parent's map cannot pull it out from under the walk. A loop:
  // this was a call per hop that re-joined the rest of the path each time (per-level recursion,
  // quadratic in the path's length). Empty segments are skipped.
  state *cur = this;
  state_ptr held; // keeps `cur` alive from the first hop on
  for_each_state_key(childname, [&](const std::string &key) {
    boost::this_thread::interruption_point();
    state_ptr child;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      auto it = cur->_children.find(key);
      if (it != cur->_children.end() && it->second) {
        child = it->second;
      } else {
        child.reset(new state(cur->_ctx, key, cur));
        cur->_children[key] = child;
        cur->_lastMod = boost::posix_time::microsec_clock::universal_time();
        cur->_initialized = true;
        cur->structureChanged();
      }
    }
    held = std::move(child);
    cur = held.get();
    return true;
  });
  return *cur;
}

// state::sharedChild
// -----------------
// Owning create-or-get analogue of operator(): walks (creating as needed) the child path, holding
// each hop as a state_ptr, and returns the terminal PINNED. Same create/lock semantics as
// operator() (child under the parent's lock, released before descending); the difference is the
// return type — the caller gets an owning pointer that keeps the node alive across a concurrent
// sweepExpired(), where operator()'s bare state& would dangle.
state::state_ptr state::sharedChild(const std::string &childname, std::vector<state_ptr> *pins) {
  return sharedChild(shared_from_this(), childname, pins);
}

// The start is the caller's (`self`): the first hop reads it through `this`, and every later hop
// is held here, or in `pins` (every hop, so the caller can safely walk the result's _parent chain).
state::state_ptr state::sharedChild(const state_ptr &self, const std::string &childname,
                                    std::vector<state_ptr> *pins) {
  boost::this_thread::interruption_point();

  state *cur = this;
  state_ptr held;
  for_each_state_key(childname, [&](const std::string &key) {
    state_ptr next;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      auto it = cur->_children.find(key);
      if (it != cur->_children.end() && it->second) {
        next = it->second;
      } else {
        next.reset(new state(cur->_ctx, key, cur));
        cur->_children[key] = next;
        cur->_lastMod = boost::posix_time::microsec_clock::universal_time();
        cur->_initialized = true;
        cur->structureChanged();
      }
    }
    if (pins)
      pins->push_back(next);
    held = std::move(next);
    cur = held.get();
    return true;
  });
  return held ? held : self;
}

// ----------------
// state::linkTo / clearLink / isLink / linkTarget / resolveLink
// ----------------
// Purpose:
//   Phase 8 link-node operations. linkTo() marks this node as a
//   reference to another absolute path; resolveLink() walks the
//   chain with cycle detection and a hop budget.
// ----------------

state &state::linkTo(const std::string &target_path) {
  std::string normalized = normalize_state_path(target_path);
  // Canonical root-link marker: any separator-only input (".",
  // "..", "  .  ", etc.) is interpreted as "link to the app
  // root" and stored as "." (DNS-style). A genuinely empty or
  // whitespace-only input still maps to "" and acts like
  // clearLink(). _linkTarget.empty() therefore continues to mean
  // "not a link"; "." means "link to root".
  if (normalized.empty() && !boost::algorithm::trim_copy(target_path).empty())
    normalized = state::SEPARATOR;
  bool changed = false;
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_linkTarget != normalized) {
      _linkTarget = normalized;
      _lastMod = boost::posix_time::microsec_clock::universal_time();
      _initialized = true;
      changed = true;
    }
  }
  if (changed) {
    structureChanged();
    linkChanged();
    if (parent())
      parent()->emitChildChanged(name());
  }
  return *this;
}

bool state::clearLink() {
  bool was_link = false, reshaped = false;
  {
    boost::mutex::scoped_lock lock(_mutex);
    was_link = !_linkTarget.empty();
    if (was_link) {
      _linkTarget.clear();
      _lastMod = boost::posix_time::microsec_clock::universal_time();
    }
    reshaped = was_link || _linkMode != link_mode::opaque || _linkWritable;
    _linkMode = link_mode::opaque;
    _linkWritable = false;
  }
  if (reshaped)
    structureChanged();
  if (was_link) {
    linkChanged();
    if (parent())
      parent()->emitChildChanged(name());
  }
  return was_link;
}

state &state::linkTo(const std::string &target_path, link_mode mode) {
  std::string normalized = normalize_state_path(target_path);
  if (normalized.empty() && !boost::algorithm::trim_copy(target_path).empty())
    normalized = state::SEPARATOR;
  bool changed = false;
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_linkTarget != normalized || _linkMode != mode) {
      _linkTarget = normalized;
      _linkMode = mode;
      _lastMod = boost::posix_time::microsec_clock::universal_time();
      _initialized = true;
      changed = true;
    }
  }
  if (changed) {
    structureChanged();
    linkChanged();
    if (parent())
      parent()->emitChildChanged(name());
  }
  return *this;
}

state::link_mode state::linkMode() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  return _linkMode;
}

state &state::setLinkMode(link_mode mode) {
  bool changed = false;
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_linkMode != mode) {
      _linkMode = mode;
      _lastMod = boost::posix_time::microsec_clock::universal_time();
      changed = true;
    }
  }
  if (changed) {
    structureChanged();
    linkChanged();
    if (parent())
      parent()->emitChildChanged(name());
  }
  return *this;
}

bool state::linkWritable() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  return _linkWritable;
}

state &state::setLinkWritable(bool writable) {
  bool changed = false;
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_linkWritable != writable) {
      _linkWritable = writable;
      _lastMod = boost::posix_time::microsec_clock::universal_time();
      changed = true;
    }
  }
  if (changed) {
    structureChanged();
    linkChanged();
    if (parent())
      parent()->emitChildChanged(name());
  }
  return *this;
}

std::string state::resolvedValue(std::size_t hop_budget) {
  // Cheap fast path: not a link, or opaque link, return own value.
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_linkTarget.empty() || _linkMode != link_mode::transparent)
      return _value;
  }
  link_resolution r = resolveLink(hop_budget);
  if (r.kind == link_resolution_kind::resolved && r.target != nullptr && r.target != this)
    return r.target->value();
  // Broken / cycle / budget exhausted: fall back to own value.
  return value();
}

boost::any state::resolvedData(std::size_t hop_budget) {
  // Cheap fast path: not a link, or opaque link, return own data.
  {
    boost::mutex::scoped_lock lock(_mutex);
    if (_linkTarget.empty() || _linkMode != link_mode::transparent)
      return _data;
  }
  link_resolution r = resolveLink(hop_budget);
  if (r.kind == link_resolution_kind::resolved && r.target != nullptr && r.target != this)
    return r.target->data();
  // Broken / cycle / budget exhausted: fall back to own data.
  return data();
}

bool state::isLink() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  return !_linkTarget.empty();
}

std::string state::linkTarget() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  return _linkTarget;
}

state *state::findDescendant(const std::string &path) {
  state *cur = this;
  const bool found = for_each_state_key(path, [&](const std::string &k) {
    boost::mutex::scoped_lock lock(cur->_mutex);
    auto it = cur->_children.find(k);
    if (it == cur->_children.end() || !it->second)
      return false;
    cur = it->second.get();
    return true;
  });
  return found ? cur : nullptr;
}

state::state_ptr state::findDescendantShared(const std::string &path,
                                             std::vector<state_ptr> *pins) {
  return findDescendantShared(shared_from_this(), path, pins);
}

// As sharedChild(self, ...): the start is the caller's, every later hop is held here or in `pins`.
state::state_ptr state::findDescendantShared(const state_ptr &self, const std::string &path,
                                             std::vector<state_ptr> *pins) {
  state *cur = this;
  state_ptr held;
  const bool found = for_each_state_key(path, [&](const std::string &k) {
    state_ptr next;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      auto it = cur->_children.find(k);
      if (it == cur->_children.end() || !it->second)
        return false;
      next = it->second; // copy the OWNING shared_ptr — pins this hop past a concurrent sweep
    }
    if (pins)
      pins->push_back(next);
    held = std::move(next);
    cur = held.get();
    return true;
  });
  if (!found)
    return state_ptr();
  return held ? held : self;
}

state *state::findThroughLinks(const std::string &path, std::size_t hop_budget) {
  return findThroughLinksShared(path, nullptr, hop_budget).get();
}

state &state::childThroughLinks(const std::string &path, bool refuse_read_only,
                                std::size_t hop_budget) {
  return *childThroughLinksShared(path, refuse_read_only, nullptr, hop_budget);
}

// The pinned walks (td 4.8). Every hop is held until the walk ends (hop_holds): the start is the
// caller's, and a link hop holds its target's chain, from the resolution.
state::state_ptr state::findThroughLinksShared(const std::string &path,
                                               std::vector<state_ptr> *pins,
                                               std::size_t hop_budget) {
  hop_holds holds(pins);
  state *cur = this;
  // Continue at a resolvable transparent link's terminal; anything else stays put.
  auto through = [&]() {
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      if (cur->_linkTarget.empty() || cur->_linkMode != link_mode::transparent)
        return;
    }
    link_resolution r = cur->resolveLink(hop_budget);
    if (r.kind == link_resolution_kind::resolved && r.target_owned)
      cur = holds.link(std::move(r));
  };
  through();
  const bool found = for_each_state_key(path, [&](const std::string &k) {
    state_ptr next;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      auto it = cur->_children.find(k);
      if (it == cur->_children.end() || !it->second)
        return false;
      next = it->second;
    }
    cur = holds.push(std::move(next));
    through();
    return true;
  });
  return found ? holds.result(*this) : state_ptr();
}

state::state_ptr state::childThroughLinksShared(const std::string &path, bool refuse_read_only,
                                                std::vector<state_ptr> *pins,
                                                std::size_t hop_budget) {
  boost::this_thread::interruption_point();

  hop_holds holds(pins);
  state *cur = this;
  for_each_state_key(path, [&](const std::string &key) {
    boost::this_thread::interruption_point();
    // Descending into `cur`: a writable transparent link sends the walk to its target (refused
    // when its chain passes a link that does not write through), a read-only one keeps it on the
    // link node's own children (or refuses). A link node exists, so nothing was created on the way
    // to one that is refused.
    bool transparent, writable;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      transparent = !cur->_linkTarget.empty() && cur->_linkMode == link_mode::transparent;
      writable = cur->_linkWritable;
    }
    if (transparent && writable) {
      cur = holds.link(cur->resolveWriteLink(hop_budget));
    } else if (transparent && refuse_read_only) {
      throw read_only_error(boost::str(
          boost::format("Cannot write through read-only transparent link: %1%") % cur->fullName()));
    }
    state_ptr child;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      auto it = cur->_children.find(key);
      if (it != cur->_children.end() && it->second) {
        child = it->second;
      } else {
        child.reset(new state(cur->_ctx, key, cur));
        cur->_children[key] = child;
        cur->_lastMod = boost::posix_time::microsec_clock::universal_time();
        cur->_initialized = true;
        cur->structureChanged();
      }
    }
    cur = holds.push(std::move(child));
    return true;
  });
  return holds.result(*this);
}

// static
std::string state::normalize_path(const std::string &path) { return normalize_state_path(path); }

state::link_resolution state::resolveLink(std::size_t hop_budget) {
  link_resolution result;

  // The root for absolute target lookup is the per-app root.
  state &root = state::instance(_ctx);

  // Visited-set keyed by absolute path. Single-tree for now;
  // when multi-tree lands the key extends to (tree_id, path).
  std::unordered_set<std::string> seen;

  // Pin the walk: hold each hop as a state_ptr (start via shared_from_this(), each subsequent hop
  // via findDescendantShared) so a concurrent sweepExpired() cannot free the node we read the link
  // target from, and collect the terminal's ancestor chain into result.target_pins so a caller that
  // MUTATES the terminal (a write walks its _parent chain) is safe too. Each hop's path comes from
  // the target STRING (normalize_path == that node's fullName, since the target is absolute) rather
  // than a fullName() _parent walk. The one remaining _parent walk is the START node's fullName()
  // just below; it is safe when the caller pinned the addressed node's chain (the state:// resolver
  // does), and is otherwise the caller's responsibility (a resolvedValue/resolvedData caller must
  // not hold an orphaned start). See docs/roadmap/STATE_LIFETIME_AND_ATOMICITY.md.
  state_ptr cur_owned = shared_from_this();
  state *cur = cur_owned.get();
  // Record the starting node's path so cycles that loop back to
  // the start (including a self-link) are detected as cycles
  // rather than mistakenly classified as "resolved".
  seen.insert(cur->fullName());
  result.visited.push_back(cur->fullName());

  while (true) {
    std::string target;
    bool writes_through = false;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      target = cur->_linkTarget;
      writes_through = cur->_linkMode == link_mode::transparent && cur->_linkWritable;
    }
    if (target.empty()) {
      // Terminal node: not a link.
      result.kind = (cur == this) ? link_resolution_kind::none : link_resolution_kind::resolved;
      result.target = cur;
      result.target_owned = cur_owned; // pin the resolved terminal for the caller
      // result.target_pins already holds this terminal's ancestor chain (set on the hop that
      // reached it); empty iff the start node was itself the terminal.
      return result;
    }

    // A link a write may not go through (visited.back() is this hop's path).
    if (!writes_through && result.read_only_hop.empty())
      result.read_only_hop = result.visited.back();

    if (result.hops >= hop_budget) {
      result.kind = link_resolution_kind::budget_exhausted;
      result.target = nullptr;
      return result;
    }

    pin_vector hop_pins; // released leaf first on a return below
    state_ptr next_owned = root.findDescendantShared(target, &hop_pins);
    if (!next_owned) {
      result.kind = link_resolution_kind::broken;
      result.target = nullptr;
      result.visited.push_back(target);
      return result;
    }
    ++result.hops;

    // The target is an app-root-absolute path, so its normalized form IS next_owned->fullName() —
    // use the string to avoid walking next_owned's (unpinned) ancestor chain.
    std::string next_path = normalize_state_path(target);
    if (!seen.insert(next_path).second) {
      result.kind = link_resolution_kind::cycle_detected;
      result.target = nullptr;
      result.visited.push_back(next_path);
      return result;
    }
    result.visited.push_back(next_path);
    // This hop's chain, kept iff it becomes the terminal's; the last hop and its chain go leaf
    // first.
    cur_owned = std::move(next_owned);
    cur = cur_owned.get();
    result.target_pins = std::move(hop_pins);
  }
}

// The chain a write routed through this link follows (state.h). A link on it that does not write
// through refuses the write there: following it would write what it only lets be read (SH12: a
// read-write hole whose target is a read-only hole wrote the read-only hole's target).
state::link_resolution state::resolveWriteLink(std::size_t hop_budget) {
  link_resolution r = resolveLink(hop_budget);
  if (r.kind != link_resolution_kind::resolved || r.target == nullptr || r.target == this)
    throw read_only_error(boost::str(
        boost::format("Cannot write through unresolvable transparent link: %1%") % fullName()));
  if (!r.read_only_hop.empty())
    throw read_only_error(boost::str(boost::format("Cannot write through read-only link: %1% "
                                                   "(from %2%)") %
                                     r.read_only_hop % fullName()));
  return r;
}

// ---------------
// state::resolveRemote
// ---------------
// Purpose:
//   Extends resolveLink() with authority-map awareness. When a
//   link target is not found locally, consults the default shard's
//   delegation manager to determine whether the target path is
//   owned by a remote cluster (resolved_remote), has an expired
//   lease (lease_expired), or is genuinely absent (broken).
// -------------------
state::remote_link_resolution state::resolveRemote(std::size_t hop_budget) {
  remote_link_resolution result;

  state &root = state::instance(_ctx);
  std::unordered_set<std::string> seen;
  state *cur = this;
  seen.insert(cur->fullName());
  result.visited.push_back(cur->fullName());

  while (true) {
    std::string target;
    {
      boost::mutex::scoped_lock lock(cur->_mutex);
      target = cur->_linkTarget;
    }
    if (target.empty()) {
      // Terminal node: not a link.
      result.kind =
          (cur == this) ? remote_resolution_kind::none : remote_resolution_kind::resolved_local;
      result.target = cur;
      result.resolved_path = cur->fullName();
      result.owner_is_local = true;
      // If a default shard exists, report its cluster_id.
      state_cluster_shard *shard = state_cluster_shard::default_for(_ctx);
      if (shard != nullptr)
        result.owner_cluster_id = shard->cluster_id();
      return result;
    }

    if (result.hops >= hop_budget) {
      result.kind = remote_resolution_kind::budget_exhausted;
      result.target = nullptr;
      return result;
    }

    state *next = root.findDescendant(target);
    if (next == nullptr) {
      // Target does not exist locally. Consult the authority map
      // via the default shard's delegation manager.
      state_cluster_shard *shard = state_cluster_shard::default_for(_ctx);
      if (shard != nullptr) {
        auto decision = shard->delegation().route(target);
        if (decision.kind == state_delegation_manager::route_kind::remote) {
          result.kind = remote_resolution_kind::resolved_remote;
          result.target = nullptr;
          result.resolved_path = target;
          result.owner_cluster_id = decision.cluster_id;
          result.endpoint = decision.endpoint;
          result.owner_is_local = false;
          result.visited.push_back(target);
          ++result.hops;
          return result;
        }
        if (decision.kind == state_delegation_manager::route_kind::expired) {
          result.kind = remote_resolution_kind::lease_expired;
          result.target = nullptr;
          result.resolved_path = target;
          result.owner_cluster_id = decision.cluster_id;
          result.endpoint = decision.endpoint;
          result.owner_is_local = false;
          result.visited.push_back(target);
          ++result.hops;
          return result;
        }
      }
      // No shard, or delegation says local but node absent: broken.
      result.kind = remote_resolution_kind::broken;
      result.target = nullptr;
      result.resolved_path = target;
      result.visited.push_back(target);
      return result;
    }
    ++result.hops;

    std::string next_path = next->fullName();
    if (!seen.insert(next_path).second) {
      result.kind = remote_resolution_kind::cycle_detected;
      result.target = nullptr;
      result.resolved_path = next_path;
      result.visited.push_back(next_path);
      return result;
    }
    result.visited.push_back(next_path);
    cur = next;
  }
}

// ---------------
// state::sendMessage
// ---------------
// Purpose:
//   Cluster-agnostic out-of-band send. Follows any link chain
//   to its terminal node, looks up the default shard for this
//   state's app context, and delegates to
//   state_cluster_shard::send_message(). The developer API never
//   names a cluster_id: routing is the shard's responsibility.
// -------------------
state::send_message_result state::sendMessage(const std::string &payload,
                                              const std::string &content_type,
                                              std::size_t hop_budget, bool binary) {
  send_message_result r;

  // 1. Resolve through any link chain.
  state *target = this;
  if (isLink()) {
    auto lr = resolveLink(hop_budget);
    switch (lr.kind) {
    case link_resolution_kind::resolved:
    case link_resolution_kind::none:
      target = lr.target;
      // Take the resolved absolute path from the walk while `lr` (and its pins) are still alive.
      // Calling target->fullName() AFTER `lr` is dropped would walk the resolved terminal's _parent
      // chain unpinned — safe today (sendMessage is scheduler-thread only) but a latent cross-node
      // hazard if this ever runs off-thread; visited.back() is already that absolute path.
      if (!lr.visited.empty())
        r.resolved_path = lr.visited.back();
      break;
    case link_resolution_kind::broken:
      r.status = send_message_result::status_kind::broken_link;
      if (!lr.visited.empty())
        r.resolved_path = lr.visited.back();
      return r;
    case link_resolution_kind::cycle_detected:
      r.status = send_message_result::status_kind::cycle_detected;
      if (!lr.visited.empty())
        r.resolved_path = lr.visited.back();
      return r;
    case link_resolution_kind::budget_exhausted:
      r.status = send_message_result::status_kind::budget_exhausted;
      if (!lr.visited.empty())
        r.resolved_path = lr.visited.back();
      return r;
    }
  }
  if (r.resolved_path.empty())
    r.resolved_path = target->fullName(); // non-link node (target == this): its own path

  // 2. Find the default shard for this app context. With no
  // shard registered (common in unit tests of pure-state code)
  // the call is a structured no-op rather than an error.
  state_cluster_shard *shard = state_cluster_shard::default_for(_ctx);
  if (shard == nullptr) {
    r.status = send_message_result::status_kind::no_shard;
    return r;
  }

  // 3. Build the message and hand off. The shard fills in
  // cluster_id from its authority map; we never name it here.
  state_message m;
  m.path = r.resolved_path;
  m.content_type = content_type;
  if (binary)
    m.bytes.assign(payload.begin(), payload.end()); // binary rides the wire `bytes` field
  else
    m.string_value = payload;

  auto sr = shard->send_message(std::move(m));
  r.owner_cluster_id = sr.owner_cluster_id;
  r.owner_is_local = sr.owner_is_local;
  r.local_admitted = sr.local_admitted;
  r.peers_delivered = sr.peers_delivered;
  r.peers_targeted = sr.peers_targeted;
  switch (sr.status) {
  case state_cluster_shard::send_message_result::status_kind::delivered:
    r.status = send_message_result::status_kind::delivered;
    break;
  case state_cluster_shard::send_message_result::status_kind::duplicate_local:
    r.status = send_message_result::status_kind::duplicate_local;
    break;
  case state_cluster_shard::send_message_result::status_kind::no_transport:
    r.status = send_message_result::status_kind::no_transport;
    break;
  }
  return r;
}

// ---------------
// state::children
// ---------------
// Purpose:
//   Returns a vector of children state object names. Filters children by
//   a regular expression if regex isn't empty.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 02/24/2012 -- Joe R. -- Adding regex support.
// 01/12/2014 -- Joe R. -- Returning empty vector if invalid regex.
std::vector<std::string> state::children(const std::string &re) {
  boost::this_thread::interruption_point();
  std::vector<std::string> ret;
  boost::regex expression;
  if (!re.empty()) {
    try {
      expression = boost::regex(re.c_str());
    } catch (boost::bad_expression &) {
      _ctx.log(
          2, boost::str(boost::format("%s :: invalid regex '%s'\n") % BOOST_CURRENT_FUNCTION % re));
      return ret;
    }
  }

  // Pre-order over the subtree, with a heap stack of levels instead of a call per level (which
  // also held every ancestor's lock while the subtree below it was listed). Each node's children
  // are snapshotted under its own lock. A child's full name is its parent's, a separator and its
  // own name -- or just its own name under a parent with an empty name -- which is fullName()'s
  // rule, carried down instead of rebuilt from the root for every node.
  struct level {
    std::vector<std::pair<state_ptr, std::string>> kids; // with their full names
    std::size_t next = 0;
  };
  const auto open = [](state &n, const std::string &n_full) {
    level l;
    const std::string &base = n._name.empty() ? std::string() : n_full;
    boost::mutex::scoped_lock lock(n._mutex);
    l.kids.reserve(n._children.size());
    for (const child_map::value_type &kv : n._children)
      if (kv.second)
        l.kids.emplace_back(kv.second, base.empty() ? kv.first : base + SEPARATOR + kv.first);
    return l;
  };
  std::vector<level> stack;
  stack.push_back(open(*this, fullName()));
  while (!stack.empty()) {
    level &l = stack.back();
    if (l.next == l.kids.size()) {
      stack.pop_back();
      continue;
    }
    std::pair<state_ptr, std::string> kid = std::move(l.kids[l.next++]);
    boost::this_thread::interruption_point();
    if (re.empty()) {
      ret.push_back(kid.second);
    } else {
      _ctx.log(6, boost::str(boost::format("%s :: check match %s\n") % BOOST_CURRENT_FUNCTION %
                             kid.second));
      if (boost::regex_match(kid.second, expression)) {
        _ctx.log(6, boost::str(boost::format("%s :: matched! %s\n") % BOOST_CURRENT_FUNCTION %
                               kid.second));
        ret.push_back(kid.second);
      }
    }
    stack.push_back(open(*kid.first, kid.second)); // invalidates `l`
  }
  return ret;
}

std::vector<std::string> state::childNames() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  std::vector<std::string> names;
  names.reserve(_children.size());
  for (const child_map::value_type &kv : _children)
    if (kv.second)
      names.push_back(kv.first);
  return names;
}

// ------------------
// state::numChildren
// ------------------
// Purpose:
//   Returns the number of children.
// ---- Change History ----
// 04/06/2012 -- Joe R. -- Creation.
size_t state::numChildren() {
  boost::this_thread::interruption_point();
  boost::mutex::scoped_lock lock(_mutex);
  return _children.size();
}

// -------- Expiring state --------

// state-delete's unlink (td 4.8): one child, no sweep and no `expiring`. Its subtree goes with the
// last pin on it, here unless the caller or another thread still holds it.
bool state::removeChild(const std::string &name) {
  boost::this_thread::interruption_point();
  state_ptr child;
  {
    boost::mutex::scoped_lock lock(_mutex);
    auto it = _children.find(name);
    if (it == _children.end() || !it->second)
      return false;
    child = std::move(it->second);
    _children.erase(it);
    _lastMod = boost::posix_time::microsec_clock::universal_time();
  }
  structureChanged();
  emitChildChanged(name);
  return true;
}

state &state::expireAt(boost::posix_time::ptime when) {
  // Root cannot be expired \u2014 there is nobody to detach it from.
  if (_parent == NULL)
    return *this;
  {
    boost::mutex::scoped_lock lock(_mutex);
    _expiryTime = when;
    _lastMod = boost::posix_time::microsec_clock::universal_time();
  }
  return *this;
}

state &state::expireAfter(boost::posix_time::time_duration d) {
  return expireAt(boost::posix_time::microsec_clock::universal_time() + d);
}

state &state::clearExpiry() {
  {
    boost::mutex::scoped_lock lock(_mutex);
    _expiryTime = boost::posix_time::ptime(); // not_a_date_time
    _lastMod = boost::posix_time::microsec_clock::universal_time();
  }
  return *this;
}

bool state::hasExpiry() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  return !_expiryTime.is_not_a_date_time();
}

boost::posix_time::ptime state::expiryTime() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  return _expiryTime;
}

bool state::isExpired() const {
  boost::mutex::scoped_lock lock(const_cast<boost::mutex &>(_mutex));
  if (_expiryTime.is_not_a_date_time())
    return false;
  return boost::posix_time::microsec_clock::universal_time() >= _expiryTime;
}

std::size_t state::sweepExpired() {
  boost::this_thread::interruption_point();

  // Post-order over the subtree, with a heap stack instead of a call per level: a node's
  // children are swept (their own subtrees first), then the node removes its expired children.
  // Each node's children are snapshotted under its mutex and walked without it (avoids deadlock
  // if subscribers re-enter via signals); the snapshot keeps them alive.
  struct level {
    state *node;
    std::vector<state_ptr> kids;
    std::size_t next = 0;
  };
  const auto open = [](state &n) {
    level l{&n, {}, 0};
    boost::mutex::scoped_lock lock(n._mutex);
    l.kids.reserve(n._children.size());
    BOOST_FOREACH (child_map::value_type &val, n._children) {
      l.kids.push_back(val.second);
    }
    return l;
  };

  std::size_t removed = 0;
  // Remove `n`'s direct children that are themselves expired.
  const auto remove_expired_children = [&removed](state &n) {
    // Collect them and erase them from the child map. Holding shared_ptrs in to_remove keeps them
    // alive long enough to fire `expiring`.
    std::vector<std::pair<std::string, state_ptr>> to_remove;
    {
      boost::mutex::scoped_lock lock(n._mutex);
      for (child_map::iterator it = n._children.begin(); it != n._children.end();) {
        if (it->second->isExpired()) {
          to_remove.push_back(std::make_pair(it->first, it->second));
          n._children.erase(it++);
        } else {
          ++it;
        }
      }
    }
    if (!to_remove.empty())
      n.structureChanged();

    // Fire `expiring` while the node is still alive, then drop our reference so the dtor (and
    // `destroyed`) fires next, then notify the parent chain that the child set changed.
    for (std::size_t i = 0; i < to_remove.size(); ++i) {
      to_remove[i].second->expiring();
      n.emitChildChanged(to_remove[i].first);
      to_remove[i].second.reset();
      ++removed;
    }
  };

  std::vector<level> stack;
  stack.push_back(open(*this));
  while (!stack.empty()) {
    level &l = stack.back();
    if (l.next < l.kids.size()) {
      state &kid = *l.kids[l.next++];
      stack.push_back(open(kid)); // invalidates `l`
      continue;
    }
    state &n = *l.node;
    remove_expired_children(n);
    stack.pop_back();
  }
  return removed;
}

// -----------------
// state::on_startup
// -----------------
// Purpose:
//   Add to the list of functions to call when first initializing cvcstate.
// ---- Change History ----
// 01/12/2014 -- Joe R. -- Creation.
// 11/12/2026 -- The callbacks are the app's own (app::slot), not a process-wide registry.
// Returns a handle the caller can use to remove the registration again.
state::startup_connection state::on_startup(app &ctx, const nullary_func &init_func) {
  return on_startup(ctx, app_init_func([init_func](app &) { init_func(); }));
}

state::startup_connection state::on_startup(app &ctx, const app_init_func &init_func) {
  const std::shared_ptr<detail::state_startup_hooks> hooks = ctx.slot<startup_hooks_slot>().hooks;
  std::size_t id = 0;
  bool started = false;
  {
    std::lock_guard<std::mutex> lock(hooks->m);
    id = ++hooks->last_id;
    hooks->hooks.push_back(std::make_pair(id, init_func));
    started = hooks->started;
  }
  if (started) // the root was made already: this one's turn is now
    init_func(ctx);
  return startup_connection(hooks, id);
}

// ------------------------------
// state::startup_connection
// ------------------------------
// Purpose:
//   Removal side of on_startup(). Both operations take the app's hooks lock,
//   as on_startup() and instancePtr()'s snapshot do, so disconnecting
//   concurrently with the app's first root creation is safe: the callback
//   either made it into that snapshot and runs once more, or it did not.
//   It can never be invoked after disconnect() has returned on the thread
//   that owns the captured storage, which is what callers need.
bool state::startup_connection::connected() const {
  const std::shared_ptr<detail::state_startup_hooks> hooks = _hooks.lock();
  if (_id == 0 || !hooks)
    return false;
  std::lock_guard<std::mutex> lock(hooks->m);
  for (const auto &entry : hooks->hooks)
    if (entry.first == _id)
      return true;
  return false;
}

bool state::startup_connection::disconnect() {
  const std::shared_ptr<detail::state_startup_hooks> hooks = _hooks.lock();
  if (_id == 0 || !hooks)
    return false;
  std::lock_guard<std::mutex> lock(hooks->m);
  for (auto it = hooks->hooks.begin(); it != hooks->hooks.end(); ++it)
    if (it->first == _id) {
      hooks->hooks.erase(it);
      return true;
    }
  return false;
}

// ------------------
// isValidStateName
// ------------------
// Purpose:
//   Validates that a state name conforms to C identifier rules:
//   - Must start with letter or underscore
//   - Can contain letters, digits, and underscores
//   - No special characters, spaces, or dashes
// ---- Change History ----
// 12/30/2025 -- Added for state name validation.
bool state::isValidStateName(const std::string &name) {
  if (name.empty()) {
    return false;
  }

  // First character must be letter or underscore. Cast to unsigned char before the <cctype>
  // call: passing a plain (possibly negative) char is UB for a byte >= 0x80 (SE-4, A12).
  char first = name[0];
  if (!std::isalpha(static_cast<unsigned char>(first)) && first != '_') {
    return false;
  }

  // Remaining characters must be alphanumeric or underscore
  for (size_t i = 1; i < name.length(); ++i) {
    char c = name[i];
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') {
      return false;
    }
  }

  return true;
}

// ------------------
// sanitizeStateName
// ------------------
// Purpose:
//   Converts an arbitrary string into a valid C identifier:
//   - Replaces invalid characters with underscores
//   - Ensures first character is valid (prepends underscore if needed)
//   - Handles empty strings
// ---- Change History ----
// 12/30/2025 -- Added for state name sanitization.
std::string state::sanitizeStateName(const std::string &name) {
  if (name.empty()) {
    return "unnamed";
  }

  std::string result;
  result.reserve(name.length());

  // Handle first character (unsigned-char cast avoids <cctype> UB on bytes >= 0x80; SE-4, A12)
  char first = name[0];
  if (std::isalpha(static_cast<unsigned char>(first)) || first == '_') {
    result += first;
  } else if (std::isdigit(static_cast<unsigned char>(first))) {
    // If starts with digit, prepend underscore
    result += '_';
    result += first;
  } else {
    // Replace invalid first character with underscore
    result += '_';
  }

  // Handle remaining characters
  for (size_t i = 1; i < name.length(); ++i) {
    char c = name[i];
    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_') {
      result += c;
    } else {
      // Replace invalid characters (including dashes, spaces, etc.) with underscore
      result += '_';
    }
  }

  return result;
}
} // namespace cvc

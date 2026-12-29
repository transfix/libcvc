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

/* $Id: State.h 5559 2012-05-11 21:43:22Z transfix $ */

#ifndef __CVC_STATE_H__
#define __CVC_STATE_H__

#include <atomic>
#include <boost/algorithm/string/trim.hpp>
#include <boost/chrono.hpp>
#include <boost/date_time/posix_time/posix_time_types.hpp>
#include <boost/enable_shared_from_this.hpp>
#include <boost/foreach.hpp>
#include <boost/function.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/property_tree/ptree.hpp>
#include <boost/shared_ptr.hpp>
#include <boost/thread/condition_variable.hpp>
#include <cstddef>
#include <cstdint>
#include <cvc/core/app.h>
#include <cvc/core/exception.h>
#include <cvc/core/namespace.h>
#include <cvc/core/types.h>
#include <functional>
#include <initializer_list>
#include <map>
#include <memory>
#include <type_traits>
#include <utility>
#include <vector>

namespace cvc {
// Forward declaration for state_future
class state;

namespace detail {
struct state_startup_hooks; // an app's on_startup() callbacks (state.cpp)
} // namespace detail

#ifndef SWIG
// A chain of node pins, top first (the tree's root, or the first hop below a walk's start, down to
// the leaf), as the pinned walks collect them (td 4.8). A std::vector of state pointers that drops
// them leaf first when it goes, is cleared or is assigned over: a chain can be the last owner of
// nodes unlinked meanwhile, and each node must die with its ancestors alive (~state: a destroyed()
// slot may walk _parent). It stands where the vector would, so the structs that hold one
// (state::link_resolution, state_exec::intrinsics_context) stay aggregates.
class pin_vector : public std::vector<boost::shared_ptr<state>> {
public:
  using base_type = std::vector<boost::shared_ptr<state>>;
  pin_vector() = default;
  pin_vector(base_type pins) : base_type(std::move(pins)) {}
  pin_vector(std::initializer_list<boost::shared_ptr<state>> pins) : base_type(pins) {}
  pin_vector(const pin_vector &) = default;
  pin_vector(pin_vector &&) noexcept = default;
  // Copy and move: the old pins go first, leaf first, then this takes `other`'s.
  pin_vector &operator=(pin_vector other) noexcept {
    clear();
    base_type::operator=(std::move(other));
    return *this;
  }
  ~pin_vector() { clear(); }
  // Drop every pin, leaf first.
  void clear() noexcept {
    while (!empty())
      pop_back();
  }
};
#endif

// ----------------
// cvc::state_future
// ----------------
// Purpose:
//   A future-like object that blocks until a state value is set.
//   Provides async access to state values with timeout support.
// ---- Change History ----
// 12/08/2025 -- Added for async state value retrieval.
template <typename T> class state_future {
public:
  state_future(state *s);

  ~state_future() {
    if (_connection.connected()) {
      _connection.disconnect();
    }
  }

  // Move constructor and assignment
  state_future(state_future &&other)
      : _state(other._state), _ready(other._ready), _has_value(other._has_value),
        _connection(std::move(other._connection)) {
    other._state = nullptr;
  }

  state_future &operator=(state_future &&other) {
    if (this != &other) {
      if (_connection.connected()) {
        _connection.disconnect();
      }
      _state = other._state;
      _ready = other._ready;
      _has_value = other._has_value;
      _connection = std::move(other._connection);
      other._state = nullptr;
    }
    return *this;
  }

  // Delete copy constructor and assignment
  state_future(const state_future &) = delete;
  state_future &operator=(const state_future &) = delete;

  // Block until value is available, then return it
  T get() {
    boost::unique_lock<boost::mutex> lock(_mutex);
    while (!_ready) {
      _condition.wait(lock);
    }
    return getValue();
  }

  // Block with timeout (returns false on timeout)
  bool wait_for(const boost::chrono::milliseconds &timeout) {
    boost::unique_lock<boost::mutex> lock(_mutex);
    return _condition.wait_for(lock, timeout, [this]() { return _ready; });
  }

  // Get value with timeout (throws on timeout)
  T get_for(const boost::chrono::milliseconds &timeout) {
    if (!wait_for(timeout)) {
      throw timeout_error("state_future timeout waiting for value");
    }
    return getValue();
  }

  // Check if value is ready without blocking
  bool is_ready() const {
    boost::mutex::scoped_lock lock(_mutex);
    return _ready;
  }

private:
  state *_state;
  bool _ready;
  bool _has_value;
  mutable boost::mutex _mutex;
  boost::condition_variable _condition;
  boost::signals2::connection _connection;

  T getValue(); // Implemented below after state is defined
};

// ----------
// cvc::state
// ----------
// Purpose:
//   Central program state manangement.  Provides a tree
//   to which property values and arbitrary data can be attached.
//   Written to be thread safe and to be used also as a thread
//   messaging system.  With xmlrpc that messaging can extend to
//   threads in other processes and nodes on the network.
// ---- Change History ----
// 02/18/2012 -- Joe R. -- Creation.
// 03/02/2012 -- Joe R. -- Added touch()
// 03/15/2012 -- Joe R. -- Added initialized flag.
// 03/16/2012 -- Joe R. -- Added reset(), ptree() and traverse()
// 03/30/2012 -- Joe R. -- Added comment and hidden field.
// 03/31/2012 -- Joe R. -- Added dataTypeName().
// 01/12/2014 -- Joe R. -- Added init_funcs and json()
// 01/13/2014 -- Joe R. -- Removing notifyXmlRpc() once and for all.
// 12/08/2025 -- Added futures API for async value retrieval.
//
// enable_shared_from_this (boost variant, matching state_ptr = boost::shared_ptr<state>): every
// live node is already shared_ptr-owned (the root via instancePtr(), children via the _children
// map), so a node can hand out its own owning pointer. This backs the owning accessors
// (findDescendantShared / sharedChild / handle) that let a caller PIN a node across a concurrent
// sweepExpired() — the bare state& / state* that operator() / findDescendant return do NOT keep the
// node alive, so a concurrent structural mutation can free it under the caller (a cross-node UAF).
class state : public boost::enable_shared_from_this<state> {
public:
  typedef boost::shared_ptr<state> state_ptr;
  typedef std::map<std::string, state_ptr> child_map;
  typedef boost::function<void(std::string)> traversal_unary_func;
  typedef boost::function<void()> nullary_func;
  typedef boost::function<void(app &)> app_init_func;

  // Handle to a single on_startup() registration.
  //
  // Startup callbacks are the app's own (on_startup(app&, ...)): each runs once, for the app it
  // was registered on, and never for another app. The handle names the app's callbacks weakly, so
  // it may outlive the app: once the app is gone it is no longer connected.
  class startup_connection {
  public:
    startup_connection() = default;

    // True while this handle still names a live registration. False for a
    // default-constructed handle, for one already disconnected, and once its app is gone.
    bool connected() const;

    // Remove the registration. Returns true if this call removed it, false
    // if it was already gone. Idempotent, and safe to call from any thread.
    bool disconnect();

  private:
    friend class state;
    startup_connection(std::weak_ptr<detail::state_startup_hooks> hooks, std::size_t id)
        : _hooks(std::move(hooks)), _id(id) {}

    std::weak_ptr<detail::state_startup_hooks> _hooks;
    std::size_t _id = 0; // 0 == never connected
  };

  // MUST be a compile-time constant, NOT an inline std::string.
  //
  // As `inline static const std::string` this had a DYNAMIC initializer, and any
  // translation unit outside libcvc that read it got an EMPTY string, because
  // the initializer for that copy had not run yet. The failure was silent and
  // total for everything built on top: stateName() computed
  // prefix + "" + child = "prefixchild", so every state_object outside libcvc
  // (all of cvcGL) wrote FLATTENED keys like "scene.lightingwarm_key" while
  // subscribing to childChanged on "scene.lighting" — a SIBLING of where its
  // own writes landed. Hence external state writes never drove any object, and
  // absolute paths could not find a state_object's values.
  //
  // `constexpr const char*` has no dynamic initialization at all, so every TU
  // and every shared object sees ".". It also preserves what the previous
  // comment was reaching for — no MSVC data-member export is required, because a
  // compile-time constant is materialised in each TU rather than exported.
  static constexpr const char *SEPARATOR = ".";

  virtual ~state();

  // ***** Main API

  // Per-app root state. Lazily creates and caches a root state on the
  // given app's data map, decoupling state ownership from app::instance().
  // Runs the app's on_startup() callbacks the first time its root is created.
  static state &instance(app &ctx);
  // The app whose tree this node is in.
  app &context() const noexcept { return _ctx; }

  const std::string &name() const { return _name; }
  const state *parent() const { return _parent; }

  // The parent's full name: the names of the ancestors from just below the first one with an
  // empty name (normally the root) down to the parent, joined with SEPARATOR; "" when there are
  // none. Built in one pass over the _parent chain, not once per level.
  std::string parentName() const;

  // This node's path from the root: parentName(), then its own name.
  std::string fullName() const;

  boost::posix_time::ptime lastMod();

  std::string value();
  std::string valueTypeName();
#ifndef SWIG
  // The value and its type name, read under one hold of the node's mutex, so a typed write
  // between them can't pair one write's text with another's type (the DSL's state-ref).
  std::pair<std::string, std::string> valueAndTypeName();
#endif
  // Set the value's declared type name directly, WITHOUT changing the value or emitting a change
  // signal, so neither watchers nor replication hear of it. Not for ordinary code, which sets the
  // type with a typed write: value<T>() or valueWithType() (replication's apply uses the latter).
  void valueTypeName(const std::string &typeName);
  std::vector<std::string>
  values(bool unique = false); // shortcut for comma separated values in value()
  // Set the value. With setValueType its type name becomes "std::string"; without, it keeps the
  // type it had. An equal value is no change: nothing is written and nothing fires, whatever the
  // node's type name.
  state &value(const std::string &v, bool setValueType = true);
  // A typed write: set the value and its type name together, under one hold of the node's mutex.
  // Unlike value(v), a change of type alone is a change: it fires valueChanged and the parent's
  // child signal, once, so replication journals the new type. An equal value and type fire
  // nothing. It routes through links as value(v) does. The DSL's typed writes (state-set-typed)
  // and replication's live apply use it.
  state &valueWithType(const std::string &v, const std::string &typeName);

  // Atomic single-node updates (docs/STATE_API.md, "Value Operations"), behind the DSL's
  // state-cas, state-swap and state-incr. Each compares or computes and assigns under one hold of
  // the node's mutex. When the value changed, each then fires valueChanged and the parent's child
  // signal, with no lock held; an unchanged value fires nothing. They write the node a read
  // through a transparent link sees: a writable transparent link writes its target, as value(v)
  // does. Unlike value(v), a transparent link that is not writable, or cannot be resolved, throws
  // read_only_error rather than taking the write on the link node, and so does a read-only node. A
  // changed value's type name becomes "std::string", unless the update is given a type rule (the
  // overloads below).
  //
  // Set the value to `desired` if it equals `expected`; true when it did (an equal `desired`
  // succeeds without writing).
  bool compareAndSetValue(const std::string &expected, const std::string &desired);
  // Set the value to `desired`; returns the value it replaced.
  std::string exchangeValue(const std::string &desired);
  // Set the value to f(old value), and return that. An exception from f leaves the node unchanged
  // and propagates. f runs under the node's mutex, so it must not touch the node.
  std::string updateValue(const std::function<std::string(const std::string &)> &f);

#ifndef SWIG
  // The type name a changed value takes in an atomic update with a rule: rule(the node's type name
  // before the update, the new value). It runs under the node's mutex, so it must not touch the
  // node; an exception from it leaves the node unchanged and propagates. The DSL's state-cas,
  // state-swap and state-incr pass state_exec::atomic_value_type, which keeps a type the new value
  // still fits.
  using value_type_rule =
      std::function<std::string(const std::string &old_type, const std::string &value)>;
  // The three updates above, with a changed value's type name from `rule`, under the same hold of
  // the mutex, instead of "std::string". An unchanged value fires nothing and keeps its type.
  bool compareAndSetValue(const std::string &expected, const std::string &desired,
                          const value_type_rule &rule);
  std::string exchangeValue(const std::string &desired, const value_type_rule &rule);
  std::string updateValue(const std::function<std::string(const std::string &)> &f,
                          const value_type_rule &rule);
  // A value in the form the node's type keeps it: form(the node's type name before the update)
  // gives the text to compare or store, worked out under the same hold of the mutex, so the type
  // it reads is the one the update replaces. The DSL's state-cas and state-swap pass one for a
  // bool, which a bool node keeps as 1 or 0 (as a typed write stores it) and any other node as
  // true or false. It must not touch the node; an exception from it leaves the node unchanged.
  using value_form = std::function<std::string(const std::string &old_type)>;
  // compareAndSetValue and exchangeValue with a rule, each text given as a form.
  bool compareAndSetValue(const value_form &expected, const value_form &desired,
                          const value_type_rule &rule);
  std::string exchangeValue(const value_form &desired, const value_type_rule &rule);
#endif

  // Get value with optional callback that fires when value changes
  template <class T>
  T value(const boost::function<void(T)> &callback = boost::function<void(T)>()) {
    if (callback) {
      // Connect callback to valueChanged signal
      valueChanged.connect([this, callback]() {
        try {
          T val = boost::lexical_cast<T>(value());
          callback(val);
        } catch (...) {
          // Silently ignore conversion errors in callback
        }
      });
    }
    return boost::lexical_cast<T>(value());
  }

  // A typed write: the value takes dataTypeName<T>() as its type name, and, as with
  // valueWithType(), a change of type alone is a change. A string literal or char pointer is text,
  // not a typed value: its type name is "std::string", as value(v)'s, and as with value(v), equal
  // text is no change. (It was the array's or pointer's own type name, such as "char [5]".)
  template <class T> state &value(const T &v) {
    std::string str_value = boost::lexical_cast<std::string>(v);
    constexpr bool is_text =
        std::is_same_v<std::remove_cv_t<std::remove_pointer_t<std::decay_t<T>>>, char>;

    // Phase 8: writes through a writable transparent link route to the
    // resolved target, mirroring the string overload
    // (state::value(const std::string&, bool) in state.cpp). Routing to the
    // TEMPLATED overload on the target keeps the target's typed
    // valueTypeName, so a typed write reaches the same target -- with the
    // same recorded type -- that a direct write on the target would.
    // Opaque links and non-writable transparent links accept writes on the
    // link node itself (the historical default). resolveWriteLink() locks each
    // node internally, so snapshot the link record under _mutex and RELEASE
    // the lock before calling it (never resolveWriteLink() while holding _mutex).
    // It throws read_only_error when the chain leads nowhere or passes a link
    // that does not write through.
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
        r.target->value(v);
        return *this;
      }
    }

    // The app's lock, outside the node's. A char array or pointer is "std::string" (a lone char
    // keeps its own type name, "char").
    constexpr bool is_char_string = is_text && std::is_pointer_v<std::decay_t<T>>;
    const std::string type_name =
        is_char_string ? std::string("std::string") : _ctx.dataTypeName<T>();
    {
      boost::mutex::scoped_lock lock(_mutex);

      // Check if this state is read-only
      if (_readOnly) {
        throw read_only_error(
            boost::str(boost::format("Cannot modify read-only state: %1%") % fullName()));
      }

      if (_value == str_value && (is_text || _valueTypeName == type_name))
        return *this; // do nothing if equal

      _valueTypeName = type_name;
      _value = str_value;
      _lastMod = boost::posix_time::microsec_clock::universal_time();
      _initialized = true;
      _revision.fetch_add(1, std::memory_order_release);
      // Notify any threads waiting for value
      _valueCondition.notify_all();
    }

    valueChanged();
    if (parent())
      parent()->emitChildChanged(name());
    return *this;
  }

  // Get a future that blocks until value is set
  template <class T> state_future<T> value_future() { return state_future<T>(this); }

  // Wait for value to be initialized, then return it
  template <class T>
  T wait_for_value(const boost::chrono::milliseconds &timeout = boost::chrono::milliseconds(0)) {
    if (timeout.count() == 0) {
      // Wait indefinitely
      boost::unique_lock<boost::mutex> lock(_mutex);
      while (!_initialized) {
        _valueCondition.wait(lock);
      }
      return boost::lexical_cast<T>(_value);
    } else {
      // Wait with timeout
      boost::unique_lock<boost::mutex> lock(_mutex);
      if (!_valueCondition.wait_for(lock, timeout, [this]() { return _initialized; })) {
        throw timeout_error("Timeout waiting for state value to be initialized");
      }
      return boost::lexical_cast<T>(_value);
    }
  }

  signal valueChanged;

  boost::any data();
  state &data(const boost::any &);

  template <class T> T data() {
    try {
      return boost::any_cast<T>(data());
    } catch (const boost::bad_any_cast &e) {
      throw type_conversion_error(
          boost::str(boost::format("Failed to cast data to requested type: %1%") % e.what()));
    }
  }

  // Get data with optional callback that fires when data changes
  template <class T> T data(const boost::function<void(T)> &callback) {
    if (callback) {
      // Connect callback to dataChanged signal
      dataChanged.connect([this, callback]() {
        try {
          T val = boost::any_cast<T>(data());
          callback(val);
        } catch (...) {
          // Silently ignore cast errors in callback
        }
      });
    }
    return boost::any_cast<T>(data());
  }

  // Wait for data to be set, then return it
  template <class T>
  T wait_for_data(const boost::chrono::milliseconds &timeout = boost::chrono::milliseconds(0)) {
    if (timeout.count() == 0) {
      // Wait indefinitely
      boost::unique_lock<boost::mutex> lock(_mutex);
      while (_data.empty()) {
        _dataCondition.wait(lock);
      }
      return boost::any_cast<T>(_data);
    } else {
      // Wait with timeout
      boost::unique_lock<boost::mutex> lock(_mutex);
      if (!_dataCondition.wait_for(lock, timeout, [this]() { return !_data.empty(); })) {
        throw timeout_error("Timeout waiting for state data to be set");
      }
      return boost::any_cast<T>(_data);
    }
  }

  template <class T> bool isData() {
    try {
      T val = data<T>();
    } catch (...) {
      return false;
    }
    return true;
  }

  std::string dataTypeName();

  signal dataChanged;

  state &operator()(const std::string &childname = std::string());
  // The full names of every node under this one (its descendants, in pre-order: each child, then
  // its own descendants, children in name order), those matching `re` when it is not empty.
  std::vector<std::string> children(const std::string &re = std::string());
  // The names of this node's own children (not their descendants), in name order.
  std::vector<std::string> childNames();
  size_t numChildren();

  // Fired on a node when something under it changes, with that thing's path relative to the
  // node. A change signals the changed node's parent and every ancestor above it, the root's
  // slots first (emitChildChanged()). Emitting childChanged directly fires only that node's
  // slots.
  map_change_signal childChanged;

  // Fire childChanged for `childname` (a path relative to this node) on this node and on each
  // ancestor, with the path relative to that ancestor: the root's slots first, this node's last.
  // That is the order the old relay (each node's first childChanged slot re-firing its parent's)
  // produced, but this is a loop, so a deep tree costs no stack per level, and a path is built
  // only for a node that has slots.
  void emitChildChanged(const std::string &childname) const;
  operator std::string() { return value(); }

  signal destroyed;

  void touch();

  bool initialized() const { return _initialized; }

  // like propertyData from CVC::App
  template <class T> std::vector<T> valueData(bool uniqueElements = false) {
    using namespace std;
    using namespace boost;
    using namespace boost::algorithm;
    vector<string> vals = values(uniqueElements);
    vector<T> ret_data;
    BOOST_FOREACH (string dkey, vals) {
      trim(dkey);
      if (cvc::state::instance(_ctx)(dkey).isData<T>())
        ret_data.push_back(cvc::state::instance(_ctx)(dkey).data<T>());
    }
    return ret_data;
  }

  // Clear this node's value, data, comment and hidden flag.
  //
  // resetChildren = true (the default) resets the subtree in place and keeps
  // every node: a node is cleared before the nodes under it and, with
  // fireCallbacks, touched after them, a child's whole subtree before the next
  // child's. A loop, not a call per level, and no lock is held while a touch
  // signals.
  //
  // resetChildren = false DESTROYS the children instead.
  // Beware: operator() returns state&, never the owning state_ptr, so the
  // parent's child map holds the only reference and dropping it deletes the
  // whole subtree. Any state& a caller still holds into that subtree
  // dangles, and a later operator() on the same path returns a fresh,
  // uninitialized node rather than the original.
  void reset(bool resetChildren = true, bool fireCallbacks = true);

  // converting to and from a boost property tree.  Useful for saving and restoring state.
  //
  // Paths are relative to this node both ways, as for operator(). ptree() is one level: an
  // entry per node of this subtree, keyed by its path relative to this node ("" for this node
  // itself), in pre-order (children in name order), holding its value, or "" for a node below
  // this one with neither a value nor children. Values only, not data(). ptree(pt) sets each
  // non-empty value at its key relative to this node, at every nesting level. So
  // n.ptree(n.ptree()) gives n its subtree back, and m.ptree(n.ptree()) copies n's values under
  // m. For the root, relative paths are full names, so a document of the root reads the same as
  // before, and ptree(pt) still loads the nested trees older versions wrote. Older versions keyed
  // a subtree's document by full names: load such a document into the root. json(), save() and
  // restore() are the same as JSON, and keep type names too (below); ptree() keeps values only.
  boost::property_tree::ptree ptree();
  operator boost::property_tree::ptree() { return ptree(); }
  void ptree(const boost::property_tree::ptree &);

  // returns a json version of the property map
  //
  // The document is written and read by state_json_writer / state_json_reader
  // (cvc/state/state_json.h), whose walks state_exec's state-json and state-from-json run a
  // slice per scheduler step. Without typed values the text is what write_json(ptree()) writes.
  // A typed value's type name (value<T>(), valueWithType()) goes in a last ".types" entry, and
  // json(j) and restore() give the value that type again; readers that don't know the entry,
  // older libcvc's and boost's read_json() with ptree(pt), skip it and load text. The reader keeps
  // read_json()'s grammar, but its container stack is on the heap, so a deeply nested document
  // costs no native stack. A malformed document sets nothing.
  std::string json();

  // sets this property tree based on a json
  void json(const std::string &j);

  void save(const std::string &filename);
  void restore(const std::string &filename);

  // Call func with the full name of this node, then of each descendant whose full name matches
  // `re` (all of them when it is empty), each once, in pre-order, children in name order. A
  // visited node's traverseEnter fires before func sees it and its traverseExit after the nodes
  // under it are visited. Descendants under a node that does not match are still visited.
  void traverse(traversal_unary_func func, const std::string &re = std::string());
  signal traverseEnter;
  signal traverseExit;

  std::string comment();
  state &comment(const std::string &c);
  signal commentChanged;

  bool hidden();
  state &hidden(bool h);
  signal hiddenChanged;

  bool readOnly();
  state &readOnly(bool ro);
  signal readOnlyChanged;

  // Named metadata beside the comment: strings keyed by name, such as a recommended "min" and
  // "max" or a "unit", for other applications to read (a UI's slider, a validator). They are not
  // the value and do not constrain it. property() of a key that is not set is "". Setting a
  // property to "" removes it. propertyChanged fires with the key. Like the comment, properties
  // replicate (state_mutation_op::set_property) and travel in snapshots, and reset() clears them.
  std::string property(const std::string &key);
  state &property(const std::string &key, const std::string &value);
  bool has_property(const std::string &key);
  std::vector<std::string> property_keys();
  std::map<std::string, std::string> properties();
  map_change_signal propertyChanged;

  // State name validation and sanitization
  static bool isValidStateName(const std::string &name);
  static std::string sanitizeStateName(const std::string &name);

  // -------- Phase 8: link nodes --------
  //
  // A link node holds an absolute path (relative to the app root)
  // pointing to another node. linkTo() makes this node a link;
  // clearLink() removes the link mark. A node may simultaneously
  // be a link and hold a value/children — resolveLink() ignores
  // the latter and follows the link target instead.
  //
  // The owning cluster_id is intentionally NOT part of the link
  // record. Cluster ownership of a path is a runtime property
  // resolved against state_authority_map; storing it here would
  // make link records stale every time delegation moved.

  enum class link_resolution_kind {
    resolved,         // chain ended at a non-link node
    cycle_detected,   // a path was revisited within the hop budget
    budget_exhausted, // hop budget hit before cycle or terminal node
    broken,           // a link target does not exist in this tree
    none              // start node was not a link (alias for resolved)
  };

  struct link_resolution {
    link_resolution_kind kind = link_resolution_kind::resolved;
    state *target = nullptr;
    // Owning pin of `target` (non-null exactly when `target` is): resolveLink walks and returns the
    // terminal held as a state_ptr, so a caller that keeps `target_owned` (or the whole result)
    // alive cannot have the resolved node freed under it by a concurrent sweepExpired().
    state_ptr target_owned;
    // Owning pins of the resolved terminal's ancestor chain (root's child .. terminal), so a caller
    // that MUTATES `target` (writes walk its _parent chain) is safe against a concurrent sweep.
    // Empty when the start node was itself the terminal (a non-link resolveLink caller). Released
    // leaf first (pin_vector).
    pin_vector target_pins;
    std::vector<std::string> visited; // ordered absolute paths
    std::size_t hops = 0;
    // The first link on the walked chain, the start included, that a write may not go through: one
    // that is not a writable transparent link (a read-only or an opaque one), by its absolute path.
    // Empty when every link the walk followed writes through. A read follows it all the same; a
    // write routed through the chain (resolveWriteLink) is refused at it.
    std::string read_only_hop;

    // The target goes before its chain, as each node must die with its ancestors alive: an
    // assignment takes the members in order (target_owned, then target_pins, leaf first), and the
    // destructor lets the target go before the members go in reverse. A destructor keeps the
    // struct an aggregate; it does make a moved resolution a copy.
    ~link_resolution() { target_owned.reset(); }
  };
#ifndef SWIG
  static_assert(std::is_aggregate_v<link_resolution>);
#endif

  // Mark this node as a link to `target_path`. `target_path` is
  // interpreted relative to the app root (leading SEPARATORs are
  // ignored, empty means root).
  //
  // Linking to the root is a valid operation. Pass "." (DNS-style)
  // or any separator-only string to express it; the canonical
  // stored form is ".". A genuinely empty or whitespace-only
  // input is treated as "clear" (stores ""), equivalent to
  // clearLink(). _linkTarget.empty() therefore still means "not
  // a link"; "." means "link to root".
  state &linkTo(const std::string &target_path);

  // Link visibility mode (Phase 8 slice 4b):
  //   * opaque (default): callers see a link node. Reading value()
  //     returns this node's own _value; resolvedValue() also
  //     returns the link's own value. The only way to reach the
  //     target is the explicit resolveLink() walker.
  //   * transparent: callers see through to the target's value.
  //     resolvedValue() walks the link chain (with the same
  //     cycle/budget guarantees as resolveLink) and returns the
  //     terminal node's value. value() still returns this node's
  //     own _value for backwards compatibility; callers that
  //     want pass-through reads must use resolvedValue().
  //
  // The mode is per-link record. clearLink() resets the mode to
  // opaque. Changing the mode fires linkChanged() and the parent
  // childChanged() the same way changing the target does.
  enum class link_mode { opaque, transparent };

  // Overload that records the link target AND its mode in one
  // call. Equivalent to linkTo(target_path) followed by
  // setLinkMode(mode), but emits one linkChanged() not two.
  state &linkTo(const std::string &target_path, link_mode mode);

  // Read/write the mode without changing the target.
  link_mode linkMode() const;
  state &setLinkMode(link_mode mode);

  // Writable transparent links (Phase 8): when a node is a transparent
  // link AND linkWritable() is true, writes to this node (state::value())
  // are routed to the resolved target with the same cycle/budget
  // semantics as resolvedValue(), when every link on the chain is a
  // writable transparent one too, and refused (read_only_error) when one
  // is not (resolveWriteLink). The default is false, in which case
  // writes land on the link node's own _value (the historical behavior).
  // Opaque links ignore this flag entirely — writes always land on the
  // link node itself. clearLink() resets the flag to false. Changing
  // the flag fires linkChanged() and the parent's childChanged()
  // identically to changing the mode.
  bool linkWritable() const;
  state &setLinkWritable(bool writable);

  // Read this node's value, following the link chain when the
  // node is a transparent link. Returns the terminal node's
  // value when resolution succeeds; on broken / cycle /
  // budget_exhausted resolutions, falls back to this node's own
  // value() for backwards compatibility. For opaque links and
  // non-links, returns this node's own value().
  std::string resolvedValue(std::size_t hop_budget = 64);

  // Read this node's data(), following the link chain when the node is a
  // transparent link. The boost::any analogue of resolvedValue(): returns
  // the terminal node's data() when resolution succeeds; on broken / cycle
  // / budget_exhausted resolutions, falls back to this node's own data()
  // for backwards compatibility. For opaque links and non-links, returns
  // this node's own data(). Like value()/resolvedValue(), the plain data()
  // getter still returns this node's own _data; callers that want
  // pass-through reads of a transparent-link node must use resolvedData().
  boost::any resolvedData(std::size_t hop_budget = 64);

  // Remove the link mark. The node's children/value are
  // preserved. Returns true if the node was a link.
  bool clearLink();

  // True if this node currently has a link target.
  bool isLink() const;

  // The current link target path (empty if not a link).
  std::string linkTarget() const;

  signal linkChanged;

  // Walk the link chain starting from this node. Stops at the
  // first non-link node, on a revisit, on hop budget exhaustion,
  // or on a missing target. Does not create nodes along the way:
  // a target that does not exist returns kind=broken.
  link_resolution resolveLink(std::size_t hop_budget = 64);

  // The chain a write routed through this writable transparent link follows: resolveLink(),
  // checked, as value(v), data(d), the atomic updates and childThroughLinks use it. The write lands
  // on the chain's terminal only when every link on the chain writes through. So it throws
  // read_only_error when one does not (its read_only_hop: a read-only link on the chain, such as a
  // read-only hole this link targets, or an opaque one), as when the chain leads nowhere (broken,
  // a cycle, the budget spent). Otherwise the result is resolved, its target set and held.
  link_resolution resolveWriteLink(std::size_t hop_budget = 64);

  // Resolve a path relative to the app root WITHOUT creating any
  // missing nodes. Returns nullptr when any segment is absent.
  // Useful for link resolution and any other read-only navigation.
  state *findDescendant(const std::string &path);

  // Path walks that see THROUGH transparent links on every hop, not only the last. findDescendant
  // and operator() walk physical children, so a path spelled through a link node ("hole.a" where
  // "hole" links to "s") finds the link node's own child, not the target's "s.a". These two are
  // for callers that address a subtree through a transparent link (an Ariadne `link:` hole, roadmap
  // §7.8.3). Opaque links are never followed, and nothing is reachable that the links themselves
  // do not point at. A link that cannot be resolved (broken / cycle / budget) is walked as the
  // plain node it is, the same fallback resolvedValue() documents. `hop_budget` bounds each
  // link's chain, as in resolveLink().
  //
  // findThroughLinks is the READ view, and creates nothing: every hop that lands on a resolvable
  // transparent link continues at its terminal target, the last hop included, so the node returned
  // is the one whose value/data/children a read should see. nullptr when a segment is absent.
  state *findThroughLinks(const std::string &path, std::size_t hop_budget = 64);

  // The shape of this node's tree: a count, shared by all of its nodes, that moves whenever a node
  // is made in the tree or taken out of it (removeChild, sweepExpired, reset(false)), or a link in
  // it is set, cleared, or changes its mode or writability. Value and data writes never move it,
  // so while it holds still a path resolves to the node it resolved to before, through links or
  // not. A cache of resolved paths (cvc::state_key) compares it with the count it resolved at and
  // walks the path again only when it moved. A subtree taken out keeps counting with the tree it
  // left.
  std::uint64_t structureEpoch() const { return _structure->load(std::memory_order_acquire); }

  // This node's revision: a count that moves each time its value or data changes, as valueChanged
  // or dataChanged fires (a write of the value it holds fires nothing and leaves it; touch() moves
  // it). A reader that keeps the count it last read can tell whether the node was written since
  // without copying the value or connecting a slot.
  std::uint64_t revision() const { return _revision.load(std::memory_order_acquire); }

  // childThroughLinks is the WRITE view, create-or-get like operator(): an interior hop on a
  // WRITABLE transparent link continues at its target (a write that cannot be resolved, or whose
  // chain passes a link that does not write through, throws read_only_error, as value(v) does:
  // resolveWriteLink), and one on a non-writable transparent link continues at the
  // link node's OWN children, so the write stays local and the target is never touched. With
  // `refuse_read_only`, that second case throws read_only_error instead (the atomics' rule: a write
  // must land on the node a read sees). The last hop is not followed: value(v)/data(d) route a
  // writable link themselves and keep a read-only one's write local.
  state &childThroughLinks(const std::string &path, bool refuse_read_only = false,
                           std::size_t hop_budget = 64);

  // Pinned forms of the two (td 4.8): the walk holds every hop as it goes, and returns the node a
  // read (or write) lands on as a state_ptr. `pins`, when given, gets every node the caller must
  // keep to mutate the result safely: the hops from this node's child down to the result, and on
  // a link hop that link's target_pins. The start node itself is not pinned (except for an empty
  // path, which returns it): a caller holds the start, as the intrinsics do through root_pins.
  state_ptr findThroughLinksShared(const std::string &path, std::vector<state_ptr> *pins = nullptr,
                                   std::size_t hop_budget = 64);
  state_ptr childThroughLinksShared(const std::string &path, bool refuse_read_only = false,
                                    std::vector<state_ptr> *pins = nullptr,
                                    std::size_t hop_budget = 64);

  // Normalize a state path to its canonical dot-separated form (trim; drop
  // leading/trailing/duplicate separators). A pure STRING operation — unlike fullName(), it never
  // walks the _parent chain, so it is the safe way to obtain a node's canonical absolute path when
  // the node may have been orphaned by a concurrent sweep (used by the state:// resolver to build
  // its canonical URI).
  static std::string normalize_path(const std::string &path);

  // Owning analogues of findDescendant() and operator(): they return the map's shared_ptr rather
  // than a bare state* / state&, so the returned node stays alive for as long as the caller holds
  // the returned state_ptr (or a `handle` wrapping it) — a concurrent sweepExpired() can then only
  // UNLINK the node from its parent, never free it under the caller. Use these (not the bare
  // accessors) whenever a node is read/used on a thread that a tree-wide sweep could run against
  // (e.g. a compute-pool worker resolving `state://…`). NOTE: the pin covers the returned node's
  // own storage (value/data/children/mutex); it does NOT pin the node's ancestor chain, so
  // fullName() / parentName() on a node whose ancestor was concurrently swept is still unsafe —
  // avoid those on a pinned-but-possibly-orphaned node (see
  // docs/roadmap/STATE_LIFETIME_AND_ATOMICITY.md).
  //
  // findDescendantShared: read-only, returns a null state_ptr when any segment is absent.
  // sharedChild: create-or-get (like operator()), returns the pinning state_ptr for the terminal.
  //
  // The optional `pins` out-vector collects an owning state_ptr for EVERY node on the resolved path
  // (root's child .. the returned node), so a caller can keep the whole ANCESTOR CHAIN alive. Pass
  // it when the caller will MUTATE the returned node (value()/data() internally call fullName() and
  // parent()->childChanged(), which walk _parent — a leaf-only pin leaves those ancestors exposed
  // to a concurrent sweep). Pass nullptr for a bare leaf pin — a read via the parent-free getters,
  // or a caller that never walks _parent, needs no more.
  state_ptr findDescendantShared(const std::string &path, std::vector<state_ptr> *pins = nullptr);
  state_ptr sharedChild(const std::string &childname = std::string(),
                        std::vector<state_ptr> *pins = nullptr);

  // The same two walks for a caller that already holds this node (td 4.8: an intrinsics context's
  // root_pins, a watch's root). `self` is that hold, and what an empty path returns; the walk takes
  // no reference on this node, so a lookup leaves its count alone.
  state_ptr findDescendantShared(const state_ptr &self, const std::string &path,
                                 std::vector<state_ptr> *pins = nullptr);
  state_ptr sharedChild(const state_ptr &self, const std::string &childname,
                        std::vector<state_ptr> *pins = nullptr);

  // RAII sugar: a movable handle that reads like a node (operator-> / operator*) while pinning it
  // alive. `handle h = node.sharedChild("a.b"); h->value("x");` keeps a.b alive for h's lifetime.
  class handle {
  public:
    handle() = default;
    explicit handle(state_ptr p) : _p(std::move(p)) {}
    state *operator->() const { return _p.get(); }
    state &operator*() const { return *_p; }
    state *get() const { return _p.get(); }
    const state_ptr &ptr() const { return _p; }
    explicit operator bool() const { return static_cast<bool>(_p); }

  private:
    state_ptr _p;
  };

  // -------- Phase 8 slice 6: pull-on-demand remote link resolution --------
  //
  // resolveRemote() extends resolveLink() by consulting the
  // default shard's delegation/authority map when a link target
  // does not exist locally. If the target path is delegated to a
  // remote cluster with a valid lease, the resolution reports
  // `resolved_remote` with the owning cluster's id and endpoint
  // so the caller (or the adapter) can pull the value on demand.
  // If the lease has expired, `lease_expired` is returned. When
  // there is no shard registered or the path is not delegated,
  // the behavior matches resolveLink (broken → broken).

  enum class remote_resolution_kind {
    resolved_local,   // chain ended at a local non-link node
    resolved_remote,  // target path is owned by a remote cluster
    cycle_detected,   // a path was revisited within the hop budget
    budget_exhausted, // hop budget hit before terminal
    broken,           // target absent locally and not delegated
    lease_expired,    // target is delegated but lease has expired
    none              // start node was not a link
  };

  struct remote_link_resolution {
    remote_resolution_kind kind = remote_resolution_kind::none;
    state *target = nullptr;      // non-null for resolved_local
    std::string resolved_path;    // final path in the chain
    std::string owner_cluster_id; // cluster owning resolved_path
    std::string endpoint;         // transport hint (remote only)
    bool owner_is_local = true;
    std::vector<std::string> visited; // ordered absolute paths
    std::size_t hops = 0;
  };

  remote_link_resolution resolveRemote(std::size_t hop_budget = 64);

  // -------- Phase 8 slice 2: cluster-agnostic out-of-band send --------
  //
  // sendMessage() delivers an out-of-band message at this node's
  // path (after following any link chain) without the caller
  // naming a cluster_id. The shard registered as the default for
  // this state's app context (see state_cluster_shard::
  // default_for) looks up the owning cluster via its authority
  // map and routes accordingly. With no shard installed the call
  // is a structured no-op (status=no_shard).

  struct send_message_result {
    enum class status_kind {
      delivered,        // routing succeeded
      no_shard,         // no default shard registered for app ctx
      broken_link,      // a link in the chain points nowhere
      cycle_detected,   // link chain looped
      budget_exhausted, // hop budget hit while resolving link
      duplicate_local,  // local bus reported a dedup hit
      no_transport,     // owner is remote but no transport set
    };
    status_kind status = status_kind::delivered;
    std::string resolved_path;      // path actually addressed
    std::string owner_cluster_id;   // resolved owner of that path
    bool owner_is_local = true;     // owner matches default shard
    std::size_t local_admitted = 0; // 1 if local bus admitted
    std::size_t peers_delivered = 0;
    std::size_t peers_targeted = 0;
  };

  // `binary` routes `payload` to the message's wire `bytes` field (for the transports' proto
  // bytes_payload) instead of `string_value`; content_type then defaults to octet-stream semantics.
  // The payload is byte-safe either way (std::string holds arbitrary octets); `binary` only picks
  // the typed wire slot so a receiver / cross-node peer sees bytes-vs-text correctly.
  send_message_result sendMessage(const std::string &payload,
                                  const std::string &content_type = std::string("text/plain"),
                                  std::size_t hop_budget = 64, bool binary = false);

  // -------- Expiring state --------
  //
  // Mark this node to be deleted at a future absolute UTC time.
  // Expiry is lazy: nothing happens until something walks the
  // tree (sweepExpired() on this node or any ancestor). On
  // expiry the `expiring` signal fires — with the node still
  // attached and still readable — and then the node (and its
  // entire subtree) is erased from its parent's child map,
  // which fires `destroyed` via the dtor.
  //
  // The root state cannot be expired; calling expireAt on a
  // node with no parent is a no-op and returns *this.
  state &expireAt(boost::posix_time::ptime when);

  // Unlink the direct child `name` now (state-delete, td 4.8): erase it from this node's
  // children, emit childChanged(name) once, and never `expiring`. The subtree is freed when the
  // last pin on it goes, on that thread. The caller keeps this node's ancestor chain pinned. False
  // when there is no such child.
  bool removeChild(const std::string &name);

  // Convenience: expireAt(microsec_clock::universal_time() + d).
  state &expireAfter(boost::posix_time::time_duration d);

  // Remove the expiry mark.
  state &clearExpiry();

  // True if an expiry time has been set on this node.
  bool hasExpiry() const;

  // The configured expiry instant, or not_a_date_time when
  // hasExpiry() is false.
  boost::posix_time::ptime expiryTime() const;

  // True iff hasExpiry() && now >= expiryTime().
  bool isExpired() const;

  // Walk this subtree (post-order) and remove every expired
  // descendant. For each removed node, fires `expiring` first
  // (subscribers may detach, snapshot, log, etc.), then erases
  // it from its parent's child map (which fires `destroyed`).
  // Returns the number of nodes removed. Safe to call
  // concurrently with normal traffic.
  std::size_t sweepExpired();

  // Fired when a node is about to be detached due to expiry.
  // Subscribers see the node still attached and readable.
  // Always followed by `destroyed` once the parent erases the
  // last shared_ptr.
  signal expiring;

  // Register a callback that runs once for `ctx`: when its root state is first created (after the
  // root's own defaults, such as __system.start), or at once if it has been already. The
  // callbacks are the app's own, kept with it, so registering one changes no other app, and they
  // run in the order registered. Disconnect the handle to take one back before it runs.
  static startup_connection on_startup(app &ctx, const nullary_func &init_func);
  static startup_connection on_startup(app &ctx, const app_init_func &init_func);

protected:
  state(app &ctx, const std::string &n = std::string(), const state *p = NULL);

  app &_ctx;
  boost::mutex _mutex;
  boost::posix_time::ptime _lastMod;

  std::string _name;
  const state *_parent;

  std::string _value;
  std::string _valueTypeName;
  boost::any _data;
  std::string _comment;
  std::map<std::string, std::string> _properties;
  bool _hidden;
  bool _readOnly;
  child_map _children;

  // The tree's structureEpoch(): one count for all of its nodes, made by the root.
  std::shared_ptr<std::atomic<std::uint64_t>> _structure;
  // revision(): moved under _mutex with each change of the value or data.
  std::atomic<std::uint64_t> _revision{0};
  void structureChanged() { _structure->fetch_add(1, std::memory_order_acq_rel); }

  // Phase 8: empty when this node is not a link.
  std::string _linkTarget;
  link_mode _linkMode = link_mode::opaque;
  bool _linkWritable = false;

  // Expiring state: not_a_date_time when no expiry is set.
  boost::posix_time::ptime _expiryTime;

  bool _initialized;

  // Condition variables for futures/blocking operations
  boost::condition_variable _valueCondition;
  boost::condition_variable _dataCondition;

  static state_ptr instancePtr(app &ctx);

private:
  friend class state_subtree_cursor; // snapshots a node's value and children under its lock

  state(const state &);

  // The atomic updates' common body. `next(old, old type name, out)` runs under the written node's
  // mutex and returns whether to store `out`. A stored value's type name is (*rule)(the old type
  // name, out), or "std::string" when `rule` is null. Returns the value the node held before.
  std::string
  atomicUpdate(const std::function<bool(const std::string &old, const std::string &old_type,
                                        std::string &out)> &next,
               const std::function<std::string(const std::string &, const std::string &)> *rule);

  // value(v) and valueWithType(v, type)'s common body. `type`, when not null, is the type name a
  // written value takes; with `typeCounts`, a change of type alone is a change.
  state &assignValue(const std::string &v, const std::string *type, bool typeCounts);
};

// Template implementations for state_future
template <typename T>
state_future<T>::state_future(state *s) : _state(s), _ready(false), _has_value(false) {
  // Connect to valueChanged signal
  _connection = _state->valueChanged.connect([this]() {
    boost::mutex::scoped_lock lock(_mutex);
    _ready = true;
    _has_value = true;
    _condition.notify_all();
  });
}

template <typename T> T state_future<T>::getValue() { return _state->template value<T>(); }
} // namespace cvc

// PascalCase aliases for consumer compat shims bypassed on case-insensitive
// filesystems (macOS).
#ifndef CVC_COMPAT_STATE_DEFINED
#define CVC_COMPAT_STATE_DEFINED
namespace cvc {
typedef state State;
}
namespace CVC {
typedef cvc::state State;
}
#endif // CVC_COMPAT_STATE_DEFINED

#endif

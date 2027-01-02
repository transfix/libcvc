/*
  Copyright 2026 The University of Texas at Austin

  state_value_codec — round-trip DSL values and evaluator state through
                      cvc::state subtrees.
*/

#include "closure_natives.h" // detail::class_constructor, class_inherited_method (MC.5)

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/data_kind.h> // a volume or a mesh held twice, and a view
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/generator.h> // detail::range_step (MC.5)
#include <cvc/state/state_exec/heap.h>      // track_captured_env
#include <cvc/state/state_exec/mesh_value.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/process_table.h> // detail::time_after
#include <cvc/state/state_exec/state_value_codec.h>
#include <cvc/state/state_list.h>
#include <deque>
#include <iterator>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cvc::state_exec {

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------
namespace {

const char *TYPE_KEY = "__type__";

void set_type(cvc::state &n, const char *t) { n(TYPE_KEY).value(std::string(t)); }

// Use findDescendant for read-only lookup — children() returns full
// qualified names (e.g. "parent.child") which makes direct name
// comparison unreliable, and operator() auto-creates missing nodes.
std::string get_type(cvc::state &n) {
  cvc::state *child = n.findDescendant(TYPE_KEY);
  if (child)
    return child->value();
  return "";
}

bool has_child(cvc::state &n, const std::string &name) { return n.findDescendant(name) != nullptr; }

// SE-3: a `bytes` value holds arbitrary octets (NUL, high bytes, non-UTF-8), which a text-oriented
// state serialization could mangle — so the codec stores bytes as base64 (RFC 4648, ASCII-safe).
std::string b64_encode(const std::string &in) {
  static const char *T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((in.size() + 2) / 3) * 4);
  auto b = [&](std::size_t i) { return static_cast<unsigned>(static_cast<unsigned char>(in[i])); };
  std::size_t i = 0;
  for (; i + 3 <= in.size(); i += 3) {
    const unsigned n = (b(i) << 16) | (b(i + 1) << 8) | b(i + 2);
    out += T[(n >> 18) & 63];
    out += T[(n >> 12) & 63];
    out += T[(n >> 6) & 63];
    out += T[n & 63];
  }
  if (i + 1 == in.size()) {
    const unsigned n = b(i) << 16;
    out += T[(n >> 18) & 63];
    out += T[(n >> 12) & 63];
    out += "==";
  } else if (i + 2 == in.size()) {
    const unsigned n = (b(i) << 16) | (b(i + 1) << 8);
    out += T[(n >> 18) & 63];
    out += T[(n >> 12) & 63];
    out += T[(n >> 6) & 63];
    out += '=';
  }
  return out;
}
std::string b64_decode(const std::string &in) {
  auto val = [](char c) -> int {
    if (c >= 'A' && c <= 'Z')
      return c - 'A';
    if (c >= 'a' && c <= 'z')
      return c - 'a' + 26;
    if (c >= '0' && c <= '9')
      return c - '0' + 52;
    if (c == '+')
      return 62;
    if (c == '/')
      return 63;
    return -1; // padding '=' or any non-base64 byte
  };
  std::string out;
  int buf = 0, bits = 0;
  for (char c : in) {
    const int v = val(c);
    if (v < 0)
      continue;
    buf = (buf << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out += static_cast<char>((buf >> bits) & 0xFF);
    }
  }
  return out;
}

// Nested lists and dicts are written and read with explicit stacks, not native recursion, and
// the state subtree they make is kept shallow too: cvc::state recurses once per TREE level on
// every write (fullName() builds the path parent by parent, childChanged() climbs to the root),
// so a list nested 100000 deep must not become a subtree 200000 deep. A list or dict
// kSpillDepth levels below where its stretch of nesting began is written into the __spill__
// table under the node encode_value was called on, as an entry of its own, and the place it
// would have gone holds a reference: __type__ "spill_ref", value the entry's index. Its own
// nesting starts again from that entry. Values at most kSpillDepth levels deep are written
// exactly as before, with no table.
//
// 8 levels make at most ~30 tree levels per stretch (a dict level is 3: __entries__, the
// index, __val__). A write that deep, under a snapshot root ~5 levels down, fits a 64 KiB
// stack (wasm's); with 16, the dicts' ~55 did not.
//
// Closures and the scopes they capture are part of the same walk. A closure's scopes are not
// written inside it: each scope the walk reaches is written once, as an entry of the __envs__
// table under the node the walk started at (its bindings, and an __outer__ reference to the
// enclosing scope), and a closure's __env__ holds a reference: __type__ "env_ref", value the
// entry's index. A closure whose scope binds the closure itself (any function made by defun)
// refers back to an entry already written instead of writing itself forever, and closures that
// share a scope share its entry, and the environment it decodes to.
//
// A list or dict the walk reaches a second time is not written again. The place it is reached
// holds a reference, __type__ "shared_ref", value an id, and the node it was first written at
// (its spill entry, if it was spilled) holds that id as __shared__. It decodes as the object its
// first place decoded to. The reader follows the writer's order, so a shared_ref always comes
// after the object it names; one that does not is refused. A list or dict reached again while
// it is still being written contains itself, and is refused as before.
//
// A snapshot is one walk (encode_evaluator_state, encode_process; Stage M's codec part, MC.2).
// Every value and scope it writes shares one __envs__ table and one __spill__ table under the
// node it was called on: for a process, each frame's expression, scopes (env, extra_env) and
// values (results, extra_vals, extra_lists), the root expression, the result, the global scope,
// the macros' bodies, the signal handlers and the exit values. That node says so with
// __one_walk__ "1". So a scope that a function's frame and its caller's frame both reach, or
// that a signal handler's closure captures, decodes as one environment, and a list two frames
// hold as one list.
//
// Snapshots from before wrote each closure's scope chain inside it (__type__ "env_chain", the
// scopes listed innermost first), and every closure body expression and scope binding value as a
// walk of its own, with its own __spill__ table. Those still decode: a closure whose __env__ is
// missing or an env_chain is one of them. (A closure written now always has an __env__: an
// env_ref, or nil.) A snapshot without __one_walk__ wrote each of its parts as a walk of its own,
// with its tables under the part's node. Those still decode too, as they did: what their parts
// shared decodes as separate copies.
constexpr std::size_t kSpillDepth = 8;
const char *SPILL_KEY = "__spill__";
const char *ENVS_KEY = "__envs__";
const char *SHARED_KEY = "__shared__";
const char *ONE_WALK_KEY = "__one_walk__";

// Any whole number is a valid __shared__ id.
constexpr std::size_t kAnyId = std::numeric_limits<std::size_t>::max();

// The non-null list or dict a value holds, or null.
const void *container_of(const value_t &v) {
  if (auto *l = std::get_if<list_ptr>(&v.v))
    return l->get();
  if (auto *d = std::get_if<dict_ptr>(&v.v))
    return d->get();
  return nullptr;
}

// Write a value that is not a non-null list, dict or closure.
void encode_leaf(cvc::state &node, const value_t &val);

// Read a value whose __type__ is `type`, which is not "list", "dict", "closure" or "spill_ref".
value_t decode_leaf(cvc::state &node, const std::string &type);

// Start the element list `items` of something with `size` elements. The length is known up
// front, so it is written once, not once per element as state_list::push_back would (every
// write signals each ancestor). An empty one gets the "0" that state_list's constructor writes.
void open_items(cvc::state &items, std::size_t size) {
  if (size > 0)
    items("__len__").value(size);
  else
    (void)state_list(items);
}

// The index an env_ref or spill_ref holds, if it is a whole number below `size`.
std::optional<std::size_t> ref_index(const std::string &ref, std::size_t size) {
  std::size_t i = 0;
  const auto [end, ec] = std::from_chars(ref.data(), ref.data() + ref.size(), i);
  if (ec != std::errc{} || end != ref.data() + ref.size() || i >= size)
    return std::nullopt;
  return i;
}

// A decoded dict with exactly the shape of a built-in exception class dict is that class
// (builtin_class_of_copy). The writer writes the shared, read-only dict as data and its init
// native decodes as nil, so a restored exception's class would otherwise be a copy: still caught
// by its chain of names, but not read-only, and stored by state-data-set by its names as a user
// class's instance, and refused by spawn-isolated (S0.1, S0.2, DI-3). A dict's __super__ is
// decoded, and relinked, before the dict is done.
void relink_builtin_class(value_t &v) {
  if (const auto *d = std::get_if<dict_ptr>(&v.v); d && *d)
    if (dict_ptr cls = builtin_class_of_copy(**d))
      v = value_t(std::move(cls));
}

// One encode walk, from the node encode_value, encode_environment, encode_evaluator_state or
// encode_process was called on. Each write() and write_env() adds to the same walk: a scope, list
// or dict an earlier one wrote is referred to, not written again.
class value_writer {
public:
  // `subject` starts the message of a refusal: "encode_value", "snapshot: process 12".
  explicit value_writer(cvc::state &root, std::string subject = "encode_value")
      : root_(root), subject_(std::move(subject)) {}

  // Write `v` at `node`, and everything it reaches.
  void write(cvc::state &node, const value_t &v) {
    begin(node, v, 0);
    drain();
  }

  // Write a reference to `env` (nil for none) at `node`, and every scope it reaches.
  void write_env(cvc::state &node, const environment_ptr &env) {
    env_ref(node, env);
    drain();
  }

private:
  enum class kind { list, dict, body, scope };

  // A list or dict the walk has written: the node it was written at, the value (held, so that
  // its address names it alone while the walk runs), and its __shared__ id once something
  // refers to it.
  struct written {
    cvc::state *node = nullptr;
    value_t keep;
    std::optional<std::size_t> id;
  };

  // Something whose elements are being written under `items`.
  struct frame {
    kind what;
    const value_t *val = nullptr;                                  // list, dict
    const std::vector<value_t> *body = nullptr;                    // body: a closure's expressions
    std::vector<std::pair<std::string, const value_t *>> bindings; // scope
    cvc::state *items = nullptr;
    std::size_t next = 0;
    std::size_t size = 0;
    std::size_t nest = 0; // how many levels below its stretch's start it is
  };

  // Write `v` into `node`: a leaf now, anything with elements by its type and a frame for them.
  void begin(cvc::state &node, const value_t &v, std::size_t nest) {
    if (const auto *cls = std::get_if<closure_ptr>(&v.v); cls && *cls) {
      begin_closure(node, **cls, nest);
      return;
    }
    // A user class's natives (MC.5): its constructor and the init or finalize it inherits hold
    // only class dicts, so they are written as those dicts (part of the walk, so they share them
    // with the class's other holders) and made again when read.
    if (const auto *fn = std::get_if<native_fn>(&v.v)) {
      if (const auto *ctor = fn->target<detail::class_constructor>()) {
        set_type(node, "class_ctor");
        class_dict(node("__class__"), ctor->cls_dict, nest + 1);
        return;
      }
      if (const auto *inherited = fn->target<detail::class_inherited_method>()) {
        set_type(node, "class_inherited");
        node("__name__").value(inherited->name);
        class_dict(node("__super__"), inherited->super_cls, nest + 1);
        return;
      }
    }
    // A generator (MC.5): a range is three numbers; any other holds an evaluator and its state,
    // which are not written, so the snapshot is refused, saying where the generator is.
    if (const auto *gen = std::get_if<generator_ptr>(&v.v); gen && *gen) {
      if (const auto *range = (*gen)->native_step.target<detail::range_step>()) {
        // Held twice (a for loop's and a binding's), it is one generator: written once, as a list
        // or dict reached twice is.
        if (const auto it = written_.find(gen->get()); it != written_.end()) {
          shared_ref(node, it->second);
          return;
        }
        written_.emplace(gen->get(), written{&node, v, std::nullopt});
        set_type(node, "range");
        node("next").value(std::to_string(range->next));
        node("end").value(std::to_string(range->end));
        node("step").value(std::to_string(range->step));
        if ((*gen)->exhausted)
          node("exhausted").value(std::string("1"));
        return;
      }
      throw std::runtime_error(subject_ + ": a generator can't be written" + where());
    }
    // A volume or a mesh, which a program changes in place, held twice is one after a restore too.
    if (const auto *obj = std::get_if<data_object_ptr>(&v.v);
        obj && *obj && kind_of(**obj) != data_kind::other) {
      if (const auto it = written_.find(obj->get()); it != written_.end()) {
        shared_ref(node, it->second);
        return;
      }
      written_.emplace(obj->get(), written{&node, v, std::nullopt});
      if (const mesh_view *view = view_of(**obj)) {
        // With its mesh, or a shared_ref to it. One level: a view is of a mesh, never of a view.
        set_type(node, "mesh_view");
        node("__array__").value(std::string(mesh_array_name(view->array)));
        begin(node("__mesh__"), value_t(view->mesh), nest);
        return;
      }
      encode_leaf(node, v);
      return;
    }
    const void *c = container_of(v);
    if (!c) {
      encode_leaf(node, v);
      return;
    }
    if (open_.count(c))
      throw std::runtime_error("encode_value: the value contains itself");
    if (const auto it = written_.find(c); it != written_.end()) {
      shared_ref(node, it->second);
      return;
    }
    open_.insert(c);
    cvc::state *target = &node;
    if (nest >= kSpillDepth) {
      if (!spill_)
        spill_.emplace(root_(SPILL_KEY));
      set_type(node, "spill_ref");
      node.value(std::to_string(spill_->size()));
      target = &spill_->push_back();
      nest = 0;
    }
    written_.emplace(c, written{target, v, std::nullopt});
    const bool is_list = std::holds_alternative<list_ptr>(v.v);
    set_type(*target, is_list ? "list" : "dict");
    cvc::state &items = (*target)(is_list ? "__elems__" : "__entries__");
    const std::size_t size =
        is_list ? std::get<list_ptr>(v.v)->size() : std::get<dict_ptr>(v.v)->size();
    open_items(items, size);
    frame f{is_list ? kind::list : kind::dict};
    f.val = &v;
    f.items = &items;
    f.size = size;
    f.nest = nest;
    stack_.push_back(std::move(f));
  }

  void begin_closure(cvc::state &node, const closure &cls, std::size_t nest) {
    set_type(node, "closure");
    state_list params(node("__params__"));
    for (const symbol &p : cls.params)
      params.push_back().value(p.name);
    node("__variadic__").value(std::string(cls.variadic ? "1" : "0"));
    env_ref(node("__env__"), cls.env_snapshot);
    cvc::state &items = node("__body__");
    open_items(items, cls.body.size());
    if (cls.body.empty())
      return;
    frame f{kind::body};
    f.body = &cls.body;
    f.items = &items;
    f.size = cls.body.size();
    f.nest = nest;
    stack_.push_back(std::move(f));
  }

  // Write a reference to the list or dict `w` at `node`, giving it a __shared__ id the first time.
  void shared_ref(cvc::state &node, written &w) {
    if (!w.id) {
      w.id = shared_ids_++;
      (*w.node)(SHARED_KEY).value(std::to_string(*w.id));
    }
    set_type(node, "shared_ref");
    node.value(std::to_string(*w.id));
  }

  // Write a reference to `env`'s entry in the __envs__ table at `node`, giving it an entry
  // (written by drain()) the first time.
  void env_ref(cvc::state &node, const environment_ptr &env) {
    if (!env) {
      set_type(node, "nil");
      return;
    }
    const auto [it, fresh] = env_index_.try_emplace(env.get(), scopes_.size());
    if (fresh) {
      if (!envs_)
        envs_.emplace(root_(ENVS_KEY));
      envs_->push_back();
      scopes_.push_back(env);
    }
    set_type(node, "env_ref");
    node.value(std::to_string(it->second));
  }

  // Start writing the next scope that has an entry but no contents yet.
  void begin_scope() {
    const std::size_t i = scopes_written_++;
    const environment_ptr env = scopes_[i]; // a copy: env_ref() may grow scopes_
    cvc::state &entry = envs_->at(i);
    if (env->outer)
      env_ref(entry("__outer__"), env->outer);
    frame f{kind::scope};
    for (const auto &[name, val] : env->bindings) {
      // Native functions can't be serialized; a restore registers the builtins again. Nor can the
      // lock form (a lock_ops: its context is the scheduler's), which rebind_natives binds again.
      // A class's natives are written (MC.5): its constructor and an inherited init or finalize
      // hold nothing but class dicts. A built-in exception class's constructor bound to its own
      // name is the environment's, which rebind_natives binds again.
      if (detail::lock_ops_of(val))
        continue;
      if (const auto *fn = std::get_if<native_fn>(&val.v)) {
        const auto *ctor = fn->target<detail::class_constructor>();
        if (ctor && ctor->cls_dict) {
          const ordered_map &cls = *ctor->cls_dict;
          const auto *own = !cls.empty() && cls.front().first == "__name__"
                                ? std::get_if<std::string>(&cls.front().second.v)
                                : nullptr;
          if (is_builtin_class_dict(ctor->cls_dict.get()) && own && *own == name)
            continue;
        } else if (!fn->target<detail::class_inherited_method>()) {
          continue;
        }
      }
      f.bindings.emplace_back(name, &val);
    }
    std::sort(f.bindings.begin(), f.bindings.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    cvc::state &items = entry("__bindings__");
    open_items(items, f.bindings.size());
    f.items = &items;
    f.size = f.bindings.size();
    if (f.size > 0)
      stack_.push_back(std::move(f));
  }

  void drain() {
    for (;;) {
      while (!stack_.empty()) {
        frame &f = stack_.back();
        if (f.next == f.size) {
          if (f.what == kind::list || f.what == kind::dict)
            open_.erase(container_of(*f.val));
          stack_.pop_back();
          continue;
        }
        const std::size_t i = f.next++;
        const std::size_t nest = f.nest + 1;
        cvc::state &slot = state_list(*f.items).at(i);
        // begin() may push, invalidating f: everything it needs is read from f first.
        switch (f.what) {
        case kind::list:
          begin(slot, (*std::get<list_ptr>(f.val->v))[i], nest);
          break;
        case kind::dict: {
          const auto &[key, val] = (*std::get<dict_ptr>(f.val->v))[i];
          slot("__key__").value(key);
          begin(slot("__val__"), val, nest);
          break;
        }
        case kind::body:
          begin(slot, (*f.body)[i], nest);
          break;
        case kind::scope: {
          const value_t *val = f.bindings[i].second;
          slot("__key__").value(f.bindings[i].first);
          begin(slot("__val__"), *val, 0);
          break;
        }
        }
      }
      if (scopes_written_ == scopes_.size())
        return;
      begin_scope();
    }
  }

public:
  // What a refusal names when no binding or key encloses the value: the part being written
  // ("frame 2"), set by the writer of a snapshot's parts.
  void set_part(std::string part) { part_ = std::move(part); }
  // What a refusal starts with from here on (a family names each member, MC.6).
  void set_subject(std::string subject) { subject_ = std::move(subject); }

private:
  // A value the walk made (a class native's dict), kept where a frame may point at it.
  const value_t &held(value_t v) {
    held_.push_back(std::move(v));
    return held_.back();
  }

  // A class native's dict (null: nil) at `node`. A dict still being written (its own entry, as a
  // class dict holding its own constructor) is referred to: the native holds it, so it is no list
  // or dict containing itself, and the reader has made it (and noted its id) by then.
  void class_dict(cvc::state &node, const dict_ptr &dict, std::size_t nest) {
    if (dict && open_.count(dict.get())) {
      shared_ref(node, written_.at(dict.get()));
      return;
    }
    begin(node, held(dict ? value_t(dict) : nil_value()), nest);
  }

  // Where the value being written is, for a refusal's message: the innermost binding or dict key
  // enclosing it, else the part being written.
  std::string where() const {
    for (auto it = stack_.rbegin(); it != stack_.rend(); ++it) {
      if (it->next == 0)
        continue;
      if (it->what == kind::scope)
        return " (bound to '" + it->bindings[it->next - 1].first + "')";
      if (it->what == kind::dict)
        return " (at key '" + (*std::get<dict_ptr>(it->val->v))[it->next - 1].first + "')";
    }
    return part_.empty() ? std::string() : " (" + part_ + ")";
  }

  cvc::state &root_;
  std::string subject_;
  std::string part_;
  std::deque<value_t> held_;
  std::vector<frame> stack_;
  std::unordered_set<const void *> open_; // the lists and dicts on stack_
  std::unordered_map<const void *, written> written_; // every list and dict written
  std::size_t shared_ids_ = 0;
  std::optional<state_list> spill_;
  std::optional<state_list> envs_;
  std::unordered_map<const environment *, std::size_t> env_index_;
  std::vector<environment_ptr> scopes_; // by entry index; kept alive while the walk runs
  std::size_t scopes_written_ = 0;
};

// Decode walks: each read() and read_env() names the node its walk started at (where its
// __spill__, __envs__ and shared objects are), so one reader reads a snapshot's one walk, part by
// part in the order they were written, or an older snapshot's walk per part.
class value_reader {
public:
  explicit value_reader(exec_context *ctx) : ctx_(ctx) {}

  // The part read from here on: a family's member (MC.6), so each scope records which member
  // first reached it.
  void set_member(std::size_t member) { member_ = member; }

  // Every scope the walk's __envs__ table made, in the order they were referred to, with the
  // member that first referred to each (MC.7).
  std::vector<decoded_scope> scopes() const {
    std::vector<decoded_scope> out;
    out.reserve(pending_.size());
    for (const pending_scope &s : pending_)
      out.push_back({s.env, s.member});
    return out;
  }

  // The value at `node`, of the walk that started at `root`.
  value_t read(cvc::state &node, cvc::state &root) {
    value_t out;
    begin(node, out, &root);
    drain();
    return out;
  }

  // The environment the reference at `node` names, of the walk that started at `root`.
  environment_ptr read_env(cvc::state &node, cvc::state &root) {
    environment_ptr env = env_at(node, &root);
    drain();
    return env;
  }

private:
  enum class kind { list, dict, body, scope };

  // Something whose elements are being read from `items`. `root` is where the walk that wrote
  // them started (its __spill__ and __envs__ tables); `own_roots` marks an older snapshot's body
  // expressions and binding values, each written as a walk of its own.
  struct frame {
    kind what;
    cvc::state *items;
    std::size_t next;
    std::size_t size;
    std::vector<value_t> *list; // list, body
    ordered_map *dict;          // dict
    environment *env;           // scope
    cvc::state *root;
    bool own_roots;
    value_t *out = nullptr; // dict: the value holding it, relinked when it is done
    std::optional<std::size_t> shared = std::nullopt; // dict: its __shared__ id, if any
    // dict: an entry is a class native not made yet (MC.5), so the dict is no built-in class (whose
    // init is exception_init) and is not relinked: the native goes in its slot once made.
    bool no_relink = false;
  };

  struct spill_table {
    std::optional<state_list> entries;
    std::vector<bool> used; // each entry is referenced once; a second reference is corrupt
  };

  // An __envs__ entry whose environment exists (something refers to it) but is not filled yet.
  struct pending_scope {
    environment_ptr env;
    cvc::state *entry;
    cvc::state *root;
    std::size_t member; // the part (a family's member) that first referred to it (MC.7)
  };

  // Every element slot is reserved up front, so a slot (a frame's `out`) stays where it is.
  void push(kind what, cvc::state &items, std::vector<value_t> *list, ordered_map *dict,
            environment *env, cvc::state *root, bool own_roots, value_t *out = nullptr,
            std::optional<std::size_t> shared = std::nullopt) {
    const std::size_t n = state_list(items).size();
    if (list)
      list->reserve(n);
    else if (dict)
      dict->reserve(n);
    stack_.push_back({what, &items, 0, n, list, dict, env, root, own_roots, out, shared});
  }

  // The __shared__ id of the list or dict written at `node`, if something later in the walk
  // refers to it.
  std::optional<std::size_t> shared_id(cvc::state &node, cvc::state *root) {
    cvc::state *id_node = node.findDescendant(SHARED_KEY);
    if (!id_node)
      return std::nullopt;
    const std::string id = id_node->value();
    const std::optional<std::size_t> i = ref_index(id, kAnyId);
    if (!i || shared_[root].count(*i))
      throw std::runtime_error("decode_value: bad __shared__ id: " + id);
    return i;
  }

  // What the shared_ref at `node` names: a list or dict already read in its walk.
  value_t shared_at(cvc::state &node, cvc::state *root) {
    const std::string ref = node.value();
    const std::optional<std::size_t> i = ref_index(ref, kAnyId);
    const auto &objects = shared_[root];
    const auto it = i ? objects.find(*i) : objects.end();
    if (it == objects.end())
      throw std::runtime_error("decode_value: bad shared_ref: " + ref);
    return it->second;
  }

  // The view of a mesh's array written at `node`, its mesh read or already read.
  value_t mesh_view_at(cvc::state &node, cvc::state *root) {
    const auto array =
        has_child(node, "__array__") ? mesh_array_named(node("__array__").value()) : std::nullopt;
    value_t mesh;
    if (array && has_child(node, "__mesh__")) {
      cvc::state &at = node("__mesh__");
      if (const std::string type = get_type(at); type == "data_object" || type == "shared_ref")
        begin(at, mesh, root);
    }
    const auto *obj = std::get_if<data_object_ptr>(&mesh.v);
    if (!obj || !*obj)
      throw std::runtime_error("decode_value: bad mesh_view");
    data_object_ptr view = make_view(*obj, *array);
    if (!view_of(*view))
      view->payload = boost::any(); // the mesh came back without its payload, and so this
    return value_t(std::move(view));
  }

  // Read the value at `node` into `out`: a leaf now, anything with elements as an empty value
  // that a frame fills.
  void begin(cvc::state &node, value_t &out, cvc::state *root) {
    cvc::state *src = &node;
    std::string type = get_type(node);
    if (type == "shared_ref") {
      out = shared_at(node, root);
      return;
    }
    if (type == "spill_ref") {
      spill_table &t = spills_[root];
      if (!t.entries) {
        if (!has_child(*root, SPILL_KEY))
          throw std::runtime_error("decode_value: spill_ref without a spill table");
        t.entries.emplace((*root)(SPILL_KEY));
        t.used.assign(t.entries->size(), false);
      }
      const std::string ref = node.value();
      const std::optional<std::size_t> i = ref_index(ref, t.used.size());
      if (!i || t.used[*i])
        throw std::runtime_error("decode_value: bad spill_ref: " + ref);
      t.used[*i] = true;
      src = &t.entries->at(*i);
      type = get_type(*src);
      if (type != "list" && type != "dict")
        throw std::runtime_error("decode_value: spill entry " + ref + " is not a list or dict");
    }
    if (type == "list") {
      auto elems = std::make_shared<std::vector<value_t>>();
      out = value_t(elems);
      if (const std::optional<std::size_t> id = shared_id(*src, root))
        shared_[root][*id] = out;
      if (has_child(*src, "__elems__"))
        push(kind::list, (*src)("__elems__"), elems.get(), nullptr, nullptr, root, false);
    } else if (type == "dict") {
      auto entries = std::make_shared<ordered_map>();
      out = value_t(entries);
      const std::optional<std::size_t> id = shared_id(*src, root);
      if (id)
        shared_[root][*id] = out; // replaced by the relinked class, if it is one, once read
      if (has_child(*src, "__entries__"))
        push(kind::dict, (*src)("__entries__"), nullptr, entries.get(), nullptr, root, false, &out,
             id);
    } else if (type == "closure") {
      begin_closure(*src, out, root);
    } else if (type == "class_ctor" || type == "class_inherited") {
      begin_class_native(*src, out, root, type == "class_ctor");
    } else if (type == "mesh_view") {
      out = mesh_view_at(*src, root);
      if (const std::optional<std::size_t> id = shared_id(*src, root))
        shared_[root][*id] = out;
    } else if (type == "range" || type == "data_object") {
      out = decode_leaf(*src, type);
      if (const std::optional<std::size_t> id = shared_id(*src, root))
        shared_[root][*id] = out; // held twice: one generator (MC.5), one volume or mesh
    } else {
      out = decode_leaf(*src, type);
    }
  }

  // A user class's constructor or inherited init/finalize (MC.5): its dict is read as part of the
  // walk, and the native is made from it once the drain has read the dict whole (relinked to a
  // built-in class, if it is one).
  void begin_class_native(cvc::state &node, value_t &out, cvc::state *root, bool ctor) {
    // The dict whose entry this is (if it is one's) must not be relinked to a built-in class when
    // it is done: the native's slot is in it until make_natives fills it.
    if (!stack_.empty() && stack_.back().what == kind::dict)
      stack_.back().no_relink = true;
    pending_native &n = natives_.emplace_back();
    n.out = &out;
    n.ctor = ctor;
    if (!ctor)
      n.name = has_child(node, "__name__") ? node("__name__").value() : std::string();
    const char *dict = ctor ? "__class__" : "__super__";
    if (!has_child(node, dict))
      return;
    // A class dict, by itself or by reference, or nil: anything else (another class native, which
    // would recurse) is corrupt.
    const std::string type = get_type(node(dict));
    if (type != "dict" && type != "shared_ref" && type != "spill_ref" && type != "nil" &&
        !type.empty())
      throw std::runtime_error("decode_value: a class native's class is a " + type);
    begin(node(dict), n.child, root);
  }

  void make_natives() {
    for (; natives_made_ < natives_.size(); ++natives_made_) {
      const pending_native &n = natives_[natives_made_];
      const auto *d = std::get_if<dict_ptr>(&n.child.v);
      if (n.ctor) {
        if (!d || !*d)
          throw std::runtime_error("decode_value: a class constructor without its class");
        *n.out = value_t(native_fn{detail::class_constructor{*d}});
      } else {
        if (n.name != "init" && n.name != "finalize")
          throw std::runtime_error("decode_value: bad inherited method: " + n.name);
        if (!n.child.is_nil() && (!d || !*d)) // a reference that named a list or a range
          throw std::runtime_error("decode_value: an inherited " + n.name + " whose class is a " +
                                   n.child.type_name());
        *n.out = value_t(native_fn{detail::class_inherited_method{d ? *d : nullptr, n.name}});
      }
    }
  }

  void begin_closure(cvc::state &node, value_t &out, cvc::state *root) {
    auto cls = std::make_shared<closure>();
    out = value_t(cls);
    if (has_child(node, "__params__")) {
      state_list params(node("__params__"));
      for (std::size_t i = 0; i < params.size(); ++i)
        cls->params.push_back(symbol{params.at(i).value()});
    }
    if (has_child(node, "__variadic__"))
      cls->variadic = node("__variadic__").value() == "1";
    // Written now: an __env__ that is an env_ref or nil. Anything else is an older snapshot.
    bool current = false;
    if (has_child(node, "__env__")) {
      cvc::state &env = node("__env__");
      const std::string type = get_type(env);
      current = type != "env_chain";
      cls->env_snapshot = env_at(env, root);
      // As the evaluators do when they make a closure: bound back into the scope it captures (a
      // defun, a class's method), it is a cycle only the collector frees (heap.h).
      track_captured_env(ctx_, cls->env_snapshot);
    }
    if (has_child(node, "__body__"))
      push(kind::body, node("__body__"), &cls->body, nullptr, nullptr, root, !current);
  }

  // The environment the reference at `node` names: an env_ref into `root`'s __envs__ table
  // (created on first reference, filled by drain()), an older snapshot's inline env_chain, or
  // null.
  environment_ptr env_at(cvc::state &node, cvc::state *root) {
    const std::string type = get_type(node);
    if (type.empty() || type == "nil")
      return nullptr;
    if (type == "env_ref") {
      std::vector<environment_ptr> &table = envs_[root];
      cvc::state *envs = root->findDescendant(ENVS_KEY);
      if (!envs)
        throw std::runtime_error("decode_value: env_ref without an __envs__ table");
      if (table.empty())
        table.resize(state_list(*envs).size());
      const std::string ref = node.value();
      const std::optional<std::size_t> i = ref_index(ref, table.size());
      if (!i)
        throw std::runtime_error("decode_value: bad env_ref: " + ref);
      if (!table[*i]) {
        table[*i] = std::make_shared<environment>();
        pending_.push_back({table[*i], &state_list(*envs).at(*i), root, member_});
      }
      return table[*i];
    }
    // An older snapshot's chain, innermost scope first. Each binding was a walk of its own.
    if (!has_child(node, "__scopes__"))
      return nullptr;
    state_list scopes(node("__scopes__"));
    std::vector<environment_ptr> chain;
    chain.reserve(scopes.size());
    for (std::size_t i = 0; i < scopes.size(); ++i) {
      auto env = std::make_shared<environment>();
      cvc::state &scope = scopes.at(i);
      if (has_child(scope, "__bindings__"))
        push(kind::scope, scope("__bindings__"), nullptr, nullptr, env.get(), nullptr, true);
      if (!chain.empty())
        chain.back()->outer = env;
      chain.push_back(std::move(env));
    }
    return chain.empty() ? nullptr : chain.front();
  }

  void drain() {
    for (;;) {
      while (!stack_.empty()) {
        frame &f = stack_.back();
        if (f.next == f.size) {
          if (f.out) {
            if (!f.no_relink)
              relink_builtin_class(*f.out);
            if (f.shared)
              shared_[f.root][*f.shared] = *f.out;
          }
          stack_.pop_back();
          continue;
        }
        cvc::state &item = state_list(*f.items).at(f.next++);
        // begin() may push, invalidating f: everything it needs is read from f first.
        switch (f.what) {
        case kind::list:
        case kind::body: {
          cvc::state *root = f.own_roots ? &item : f.root;
          value_t &slot = f.list->emplace_back();
          begin(item, slot, root);
          break;
        }
        case kind::dict: {
          cvc::state *root = f.root;
          std::string key = item("__key__").value();
          value_t &slot = f.dict->emplace_back(std::move(key), value_t{}).second;
          begin(item("__val__"), slot, root);
          break;
        }
        case kind::scope: {
          const bool own_roots = f.own_roots;
          cvc::state *root = f.root;
          value_t &slot = f.env->bindings[item("__key__").value()]; // a stable reference
          cvc::state &val = item("__val__");
          begin(val, slot, own_roots ? &val : root);
          break;
        }
        }
      }
      if (filled_ == pending_.size())
        break;
      const pending_scope p = pending_[filled_++]; // a copy: env_at() may grow pending_
      if (has_child(*p.entry, "__outer__"))
        p.env->outer = env_at((*p.entry)("__outer__"), p.root);
      if (has_child(*p.entry, "__bindings__"))
        push(kind::scope, (*p.entry)("__bindings__"), nullptr, nullptr, p.env.get(), p.root, false);
    }
    make_natives();
    check_chains();
  }

  // An __outer__ reference may only lead outward: a scope chain that comes back to itself would
  // make every lookup through it loop forever. Each drain checks the scopes filled since the
  // last one; a chain that reaches a scope checked before stops there.
  void check_chains() {
    for (; checked_ < pending_.size(); ++checked_) {
      std::vector<const environment *> path;
      for (const environment *e = pending_[checked_].env.get(); e; e = e->outer.get()) {
        const auto [it, fresh] = chain_done_.try_emplace(e, false);
        if (!fresh) {
          if (it->second)
            break;
          // Unlink them all, or the loop would never be freed.
          for (const pending_scope &p : pending_)
            p.env->outer.reset();
          throw std::runtime_error("decode_value: an __outer__ chain loops back on itself");
        }
        path.push_back(e);
      }
      for (const environment *e : path)
        chain_done_[e] = true;
    }
  }

  exec_context *ctx_; // where the closures it decodes are tracked (null: nowhere)
  std::size_t member_ = 0; // the part being read (set_member)
  std::vector<frame> stack_;
  std::unordered_map<cvc::state *, spill_table> spills_;                // by walk root
  std::unordered_map<cvc::state *, std::vector<environment_ptr>> envs_; // by walk root
  std::unordered_map<cvc::state *, std::unordered_map<std::size_t, value_t>> shared_; // by root
  // A class native waiting for its dict: the slot it goes in, the dict's slot, and which it is.
  struct pending_native {
    value_t *out = nullptr;
    value_t child;
    std::string name; // class_inherited: "init" or "finalize"
    bool ctor = false;
  };
  std::deque<pending_native> natives_; // a deque: a frame points at `child`
  std::size_t natives_made_ = 0;
  std::vector<pending_scope> pending_; // every __envs__ entry referred to, in that order
  std::size_t filled_ = 0;             // pending_ scopes filled
  std::size_t checked_ = 0;            // pending_ scopes whose chains were checked
  std::unordered_map<const environment *, bool> chain_done_; // false: on the chain being walked
};

} // namespace

// ---------------------------------------------------------------------------
// encode_value / decode_value
// ---------------------------------------------------------------------------

void encode_value(cvc::state &root, const value_t &val) { value_writer(root).write(root, val); }

value_t decode_value(cvc::state &root, exec_context *ctx) {
  return value_reader(ctx).read(root, root);
}

namespace {

void encode_leaf(cvc::state &node, const value_t &val) {
  // A lock wait's handle is written as nil (gap G-1): a restored waiter waits afresh, and never
  // shares the original's wait.
  if (const auto *obj = std::get_if<data_object_ptr>(&val.v);
      obj && *obj && (*obj)->type_name == detail::kLockWaitType) {
    set_type(node, "nil");
    return;
  }
  std::visit(
      [&](auto &&arg) {
        using T = std::decay_t<decltype(arg)>;

        if constexpr (std::is_same_v<T, std::monostate>) {
          set_type(node, "nil");
        } else if constexpr (std::is_same_v<T, bool>) {
          set_type(node, "bool");
          node.value(std::string(arg ? "true" : "false"));
        } else if constexpr (std::is_same_v<T, int64_t>) {
          set_type(node, "int");
          node.value(std::to_string(arg));
        } else if constexpr (std::is_same_v<T, double>) {
          set_type(node, "double");
          // Use enough precision for round-trip
          char buf[32];
          std::snprintf(buf, sizeof(buf), "%.17g", arg);
          node.value(std::string(buf));
        } else if constexpr (std::is_same_v<T, std::string>) {
          set_type(node, "string");
          node.value(arg);
        } else if constexpr (std::is_same_v<T, symbol>) {
          set_type(node, "symbol");
          node.value(arg.name);
        } else if constexpr (std::is_same_v<T, list_ptr>) {
          set_type(node, "list"); // null: a non-null list is the walk's
        } else if constexpr (std::is_same_v<T, dict_ptr>) {
          set_type(node, "dict"); // null: a non-null dict is the walk's
        } else if constexpr (std::is_same_v<T, closure_ptr>) {
          set_type(node, "closure"); // null: a non-null closure is the walk's
        } else if constexpr (std::is_same_v<T, native_fn>) {
          set_type(node, "native_fn");
          // Can't serialize functions — store a marker
          node.value(std::string("__native__"));
        } else if constexpr (std::is_same_v<T, data_object_ptr>) {
          set_type(node, "data_object");
          if (arg) {
            node("__data_type__").value(arg->type_name);
            // The payload is boost::any — store it via state::data(). A handle to an async call
            // is one exception: the call can't resume after a restore (3.9), so its handle
            // decodes empty. The lock form is the other: its payload is a scheduler's context,
            // and it decodes as nil.
            if (arg->type_name != detail::kAwaitableType && arg->type_name != detail::kLockOpsType)
              node.data(arg->payload);
          }
        } else if constexpr (std::is_same_v<T, bytes_value>) {
          set_type(node, "bytes"); // SE-3: base64 so arbitrary octets survive text serialization
          node.value(b64_encode(arg.data));
        }
      },
      val.v);
}

value_t decode_leaf(cvc::state &node, const std::string &type) {
  if (type.empty() || type == "nil")
    return nil_value();

  if (type == "bool")
    return value_t(node.value() == "true");

  if (type == "int")
    return value_t(static_cast<int64_t>(std::stoll(node.value())));

  if (type == "double")
    return value_t(std::stod(node.value()));

  if (type == "string")
    return value_t(node.value());

  if (type == "bytes") // SE-3
    return make_bytes(b64_decode(node.value()));

  if (type == "symbol")
    return value_t(symbol{node.value()});

  if (type == "native_fn") {
    // Can't restore native functions — return nil
    return nil_value();
  }

  if (type == "range") { // MC.5: a range generator, from where it was
    const auto number = [&](const char *key) -> int64_t {
      cvc::state *n = node.findDescendant(key);
      return n ? static_cast<int64_t>(std::stoll(n->value())) : 0;
    };
    const int64_t step = number("step");
    if (step == 0)
      throw std::runtime_error("decode_value: a range with no step");
    auto gen = std::make_shared<generator>(std::make_shared<environment>());
    gen->native_step = detail::range_step{number("next"), number("end"), step};
    cvc::state *exhausted = node.findDescendant("exhausted");
    gen->exhausted = exhausted && exhausted->value() == "1";
    return value_t(std::move(gen));
  }

  if (type == "data_object") {
    auto dobj = std::make_shared<data_object>();
    if (has_child(node, "__data_type__"))
      dobj->type_name = node("__data_type__").value();
    if (dobj->type_name == detail::kLockOpsType)
      return nil_value(); // the restoring context's with-lock is bound again (rebind_natives)
    dobj->payload = node.data();
    return value_t(std::move(dobj));
  }

  throw std::runtime_error("decode_value: unknown type: " + type);
}

} // namespace

// ---------------------------------------------------------------------------
// encode_environment / decode_environment
// ---------------------------------------------------------------------------

void encode_environment(cvc::state &node, const environment_ptr &env) {
  value_writer(node).write_env(node, env);
}

environment_ptr decode_environment(cvc::state &node, exec_context *ctx) {
  return value_reader(ctx).read_env(node, node);
}

// ---------------------------------------------------------------------------
// encode_eval_frame
// ---------------------------------------------------------------------------
namespace {

std::string phase_to_string(eval_phase p) {
  switch (p) {
  case eval_phase::init:
    return "init";
  case eval_phase::eval_args:
    return "eval_args";
  case eval_phase::apply:
    return "apply";
  case eval_phase::if_cond:
    return "if_cond";
  case eval_phase::if_branch:
    return "if_branch";
  case eval_phase::begin_next:
    return "begin_next";
  case eval_phase::while_cond:
    return "while_cond";
  case eval_phase::while_body:
    return "while_body";
  case eval_phase::for_body:
    return "for_body";
  case eval_phase::set_value:
    return "set_value";
  case eval_phase::let_bindings:
    return "let_bindings";
  case eval_phase::let_body:
    return "let_body";
  case eval_phase::return_value:
    return "return_value";
  case eval_phase::eval_inner:
    return "eval_inner";
  case eval_phase::super_args:
    return "super_args";
  case eval_phase::defclass_methods:
    return "defclass_methods";
  case eval_phase::yield_value:
    return "yield_value";
  case eval_phase::break_unwind:
    return "break_unwind";
  case eval_phase::try_body:
    return "try_body";
  case eval_phase::try_handler:
    return "try_handler";
  case eval_phase::try_finally:
    return "try_finally";
  case eval_phase::raise_value:
    return "raise_value";
  case eval_phase::await_call:
    return "await_call";
  case eval_phase::lock_enter:
    return "lock_enter";
  case eval_phase::lock_body:
    return "lock_body";
  case eval_phase::and_next:
    return "and_next";
  case eval_phase::or_next:
    return "or_next";
  case eval_phase::set_outer_value:
    return "set_outer_value";
  }
  return "init";
}

eval_phase string_to_phase(const std::string &s) {
  if (s == "eval_args")
    return eval_phase::eval_args;
  if (s == "apply")
    return eval_phase::apply;
  if (s == "if_cond")
    return eval_phase::if_cond;
  if (s == "if_branch")
    return eval_phase::if_branch;
  if (s == "begin_next")
    return eval_phase::begin_next;
  if (s == "while_cond")
    return eval_phase::while_cond;
  if (s == "while_body")
    return eval_phase::while_body;
  if (s == "for_body")
    return eval_phase::for_body;
  if (s == "set_value")
    return eval_phase::set_value;
  if (s == "let_bindings")
    return eval_phase::let_bindings;
  if (s == "let_body")
    return eval_phase::let_body;
  if (s == "return_value")
    return eval_phase::return_value;
  if (s == "eval_inner")
    return eval_phase::eval_inner;
  if (s == "super_args")
    return eval_phase::super_args;
  if (s == "defclass_methods")
    return eval_phase::defclass_methods;
  if (s == "yield_value")
    return eval_phase::yield_value;
  if (s == "break_unwind")
    return eval_phase::break_unwind;
  if (s == "try_body")
    return eval_phase::try_body;
  if (s == "try_handler")
    return eval_phase::try_handler;
  if (s == "try_finally")
    return eval_phase::try_finally;
  if (s == "raise_value")
    return eval_phase::raise_value;
  if (s == "await_call")
    return eval_phase::await_call;
  if (s == "lock_enter")
    return eval_phase::lock_enter;
  if (s == "lock_body")
    return eval_phase::lock_body;
  if (s == "and_next")
    return eval_phase::and_next;
  if (s == "or_next")
    return eval_phase::or_next;
  if (s == "set_outer_value")
    return eval_phase::set_outer_value;
  return eval_phase::init;
}

// Where a snapshot's parts are read from: the walk that started at `root`, which holds
// __one_walk__, or (an older snapshot, `root` null) a walk per part, started at the part's node.
// The parts are read in the order they were written, as a shared_ref needs.
struct part_reader {
  value_reader &r;
  cvc::state *root;

  value_t value(cvc::state &node) { return r.read(node, root ? *root : node); }
  environment_ptr env(cvc::state &node) { return r.read_env(node, root ? *root : node); }
};

// Where the snapshot at `node` was written from as one walk: `node`, if it says so; null for an
// older snapshot.
cvc::state *one_walk_root(cvc::state &node) {
  return has_child(node, ONE_WALK_KEY) ? &node : nullptr;
}

void encode_value_list(value_writer &w, cvc::state &node, const std::vector<value_t> &vals) {
  state_list sl(node);
  for (auto &v : vals)
    w.write(sl.push_back(), v);
}

std::vector<value_t> decode_value_list(part_reader &p, cvc::state &node) {
  state_list sl(node);
  std::vector<value_t> result;
  result.reserve(sl.size());
  for (size_t i = 0; i < sl.size(); ++i)
    result.push_back(p.value(sl.at(i)));
  return result;
}

void encode_frame(value_writer &w, cvc::state &node, const eval_frame &f) {
  w.write(node("expr"), f.expr);
  w.write_env(node("env"), f.env);
  node("phase").value(phase_to_string(f.phase));
  node("index").value(std::to_string(f.index));

  // results
  if (!f.results.empty())
    encode_value_list(w, node("results"), f.results);

  // extra_vals
  if (!f.extra_vals.empty())
    encode_value_list(w, node("extra_vals"), f.extra_vals);

  // extra_strs
  if (!f.extra_strs.empty()) {
    state_list sl(node("extra_strs"));
    for (auto &s : f.extra_strs)
      sl.push_back().value(s);
  }

  // extra_lists
  if (!f.extra_lists.empty()) {
    state_list sl(node("extra_lists"));
    for (auto &inner : f.extra_lists)
      encode_value_list(w, sl.push_back(), inner);
  }

  // extra_env
  if (f.extra_env)
    w.write_env(node("extra_env"), f.extra_env);

  if (f.function_body)
    node("function_body").value("1");
}

eval_frame decode_frame(part_reader &p, cvc::state &node) {
  eval_frame f;
  f.expr = p.value(node("expr"));
  f.env = p.env(node("env"));
  f.phase = string_to_phase(node("phase").value());
  f.index = std::stoll(node("index").value());

  if (has_child(node, "results"))
    f.results = decode_value_list(p, node("results"));

  if (has_child(node, "extra_vals"))
    f.extra_vals = decode_value_list(p, node("extra_vals"));

  if (has_child(node, "extra_strs")) {
    state_list sl(node("extra_strs"));
    for (size_t i = 0; i < sl.size(); ++i)
      f.extra_strs.push_back(sl.at(i).value());
  }

  if (has_child(node, "extra_lists")) {
    state_list sl(node("extra_lists"));
    for (size_t i = 0; i < sl.size(); ++i)
      f.extra_lists.push_back(decode_value_list(p, sl.at(i)));
  }

  if (has_child(node, "extra_env"))
    f.extra_env = p.env(node("extra_env"));

  f.function_body = has_child(node, "function_body");

  return f;
}

} // namespace

// ---------------------------------------------------------------------------
// encode_evaluator_state
// ---------------------------------------------------------------------------

namespace {
// One value of one frame written in place of what the frame holds: a parked lock waiter's wait
// child's TIMEOUT, written as what is left of it (encode_process).
struct frame_patch {
  std::size_t frame = 0;
  value_t timeout;
};

// Write `es` at `node`, every value and scope as part of `w`'s walk.
void encode_state_impl(value_writer &w, cvc::state &node, const evaluator_state &es,
                       const std::optional<frame_patch> &patch);

// Read the state encode_state_impl wrote at `node`, in the same order.
evaluator_state decode_state_impl(part_reader &p, cvc::state &node);
} // namespace

void encode_evaluator_state(cvc::state &node, const evaluator_state &es) {
  node(ONE_WALK_KEY).value(std::string("1"));
  value_writer w(node);
  encode_state_impl(w, node, es, std::nullopt);
}

namespace {
void encode_state_impl(value_writer &w, cvc::state &node, const evaluator_state &es,
                       const std::optional<frame_patch> &patch) {
  set_type(node, "evaluator_state");

  // Root expression
  w.write(node("root_expr"), es.root_expr);

  // Result
  w.set_part("the result");
  w.write(node("result"), es.result);
  w.set_part(std::string());

  // Done flag
  node("done").value(std::string(es.done ? "1" : "0"));

  // Frame stack. Deep-data work in flight is not kept (see data_step_nodes below), and the frame
  // waiting on the outermost work runs its call again after a restore: the frames of DSL
  // functions that work called are left out, and the frame keeps only its arguments.
  {
    // A heap measurement waits on no frame, so it never shortens the stack.
    std::size_t keep = es.stack.size();
    std::size_t frame_args = 0;
    bool trims = false;
    for (const pending_data_work *w = es.data_work.get(); w; w = w->outer.get()) {
      if (w->what == pending_data_work::kind::heap_measure)
        continue;
      keep = std::min(w->base, es.stack.size());
      frame_args = w->frame_args;
      trims = true;
    }
    state_list sl(node("stack"));
    for (std::size_t i = 0; i < keep; ++i) {
      w.set_part("frame " + std::to_string(i));
      if (i + 1 == keep && trims && es.stack[i].results.size() > frame_args) {
        eval_frame waiting = es.stack[i];
        waiting.results.resize(frame_args);
        encode_frame(w, sl.push_back(), waiting);
      } else if (patch && patch->frame == i) {
        eval_frame waiting = es.stack[i];
        waiting.extra_lists[0][2] = patch->timeout;
        encode_frame(w, sl.push_back(), waiting);
      } else {
        encode_frame(w, sl.push_back(), es.stack[i]);
      }
    }
    w.set_part(std::string());
  }

  // Global environment
  if (es.global_env)
    w.write_env(node("global_env"), es.global_env);

  // User macros — store as state_list entries with explicit names
  if (!es.user_macros.empty()) {
    state_list ml(node("user_macros"));
    for (auto &[name, macro] : es.user_macros) {
      auto &entry = ml.push_back();
      entry("__name__").value(name);
      // Params
      state_list pl(entry("params"));
      for (auto &p : macro.first)
        pl.push_back().value(p.name);
      // Body
      w.write(entry("body"), macro.second);
    }
  }

  // A script still being read (parser.step_tokens): keep its source and parser settings; the
  // restored state reads it again from the start.
  if (es.reading) {
    auto &r = node("reading");
    r("source").value(es.reading->source());
    r("max_depth").value(std::to_string(es.reading->options().max_depth));
    r("step_tokens").value(std::to_string(es.reading->options().step_tokens));
    if (es.reading->options().dialect == text_dialect::clew) // absent: s-expressions
      r("dialect").value("clew");
  }

  // Deep-data slicing (data.step_nodes). Work in flight is not kept: after a restore the waiting
  // native call or macro expansion runs again.
  if (es.data_step_nodes > 0)
    node("data_step_nodes").value(std::to_string(es.data_step_nodes));

  // Stats snapshot
  node("step_count").value(std::to_string(es.stats.get_step_count()));
}
} // namespace

// ---------------------------------------------------------------------------
// decode_evaluator_state
// ---------------------------------------------------------------------------

evaluator_state decode_evaluator_state(cvc::state &node, exec_context *ctx) {
  value_reader r(ctx);
  part_reader p{r, one_walk_root(node)};
  return decode_state_impl(p, node);
}

namespace {
evaluator_state decode_state_impl(part_reader &p, cvc::state &node) {
  evaluator_state es;

  // Root expression
  es.root_expr = p.value(node("root_expr"));

  // Result
  es.result = p.value(node("result"));

  // Done
  es.done = has_child(node, "done") && node("done").value() == "1";

  // Frame stack
  if (has_child(node, "stack")) {
    state_list sl(node("stack"));
    for (size_t i = 0; i < sl.size(); ++i)
      es.stack.push_back(decode_frame(p, sl.at(i)));
  }

  // Global environment
  if (has_child(node, "global_env"))
    es.global_env = p.env(node("global_env"));

  // User macros
  if (has_child(node, "user_macros")) {
    state_list ml(node("user_macros"));
    for (size_t i = 0; i < ml.size(); ++i) {
      auto &entry = ml.at(i);
      std::string name = entry("__name__").value();
      std::vector<symbol> params;
      if (has_child(entry, "params")) {
        state_list pl(entry("params"));
        for (size_t j = 0; j < pl.size(); ++j)
          params.push_back(symbol{pl.at(j).value()});
      }
      value_t body = p.value(entry("body"));
      es.user_macros[name] = {std::move(params), std::move(body)};
    }
  }

  if (has_child(node, "data_step_nodes")) {
    const std::string v = node("data_step_nodes").value();
    std::size_t n = 0;
    const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
    if (ec == std::errc{} && end == v.data() + v.size())
      es.data_step_nodes = n;
  }

  // A script still being read restarts its reading from the beginning.
  if (has_child(node, "reading")) {
    auto &r = node("reading");
    parse_options opts;
    const auto size_of = [&](const char *key, std::size_t fallback) {
      const std::string v = r(key).value();
      std::size_t n = fallback;
      const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
      return ec == std::errc{} && end == v.data() + v.size() ? n : fallback;
    };
    opts.max_depth = size_of("max_depth", opts.max_depth);
    opts.step_tokens = size_of("step_tokens", 1); // a reading state always has a positive slice
    if (opts.step_tokens == 0)
      opts.step_tokens = 1;
    if (has_child(r, "dialect") && r("dialect").value() == "clew")
      opts.dialect = text_dialect::clew;
    es.reading = std::make_shared<script_reader>(r("source").value(), opts);
  }

  return es;
}
} // namespace

// ---------------------------------------------------------------------------
// encode_process / decode_process
// ---------------------------------------------------------------------------

namespace {
std::string number_text(double d) {
  char buf[32];
  std::snprintf(buf, sizeof buf, "%.17g", d);
  return buf;
}

std::string child_text(cvc::state &node, const char *key) {
  return has_child(node, key) ? node(key).value() : std::string();
}

uint64_t child_u64(cvc::state &node, const char *key) {
  const std::string v = child_text(node, key);
  uint64_t n = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), n);
  return ec == std::errc{} && end == v.data() + v.size() ? n : 0;
}

double child_double(cvc::state &node, const char *key) {
  const std::string v = child_text(node, key);
  if (v.empty())
    return 0.0;
  try {
    return std::stod(v);
  } catch (const std::exception &) {
    return 0.0;
  }
}

constexpr step_kind kStepKinds[] = {step_kind::eval, step_kind::read, step_kind::data,
                                    step_kind::async};
constexpr const char *kStepKindKeys[] = {"eval", "read", "data", "async"};
} // namespace

namespace {
// `natives`' native functions bound in `scope` where it binds none of that name, and its lock form
// where the name is unbound, nil or another lock form (a decoded or stale one): a program's own
// with-lock stays. With `others` (the natives of the other members that reach `scope`), only the
// names each of them binds alike (a native, a lock form): one member's natives (a provider the
// others lack) don't reach another through a scope they share.
void bind_natives_in(environment &scope, const environment &natives,
                     std::span<const environment *const> others = {}) {
  const auto everyone_has = [&](const auto &name, bool lock) {
    for (const environment *o : others) {
      const auto it = o->bindings.find(name);
      if (it == o->bindings.end() || (lock ? !detail::lock_ops_of(it->second)
                                           : !std::holds_alternative<native_fn>(it->second.v)))
        return false;
    }
    return true;
  };
  for (const auto &[name, v] : natives.bindings) {
    if (std::holds_alternative<native_fn>(v.v) && !scope.bindings.count(name)) {
      if (everyone_has(name, false))
        scope.bindings.emplace(name, v);
    } else if (detail::lock_ops_of(v) && everyone_has(name, true)) {
      const auto it = scope.bindings.find(name);
      if (it == scope.bindings.end())
        scope.bindings.emplace(name, v);
      else if (it->second.is_nil() || detail::lock_ops_of(it->second))
        it->second = v;
    }
  }
}

// The natives of each member that reaches a scope, each once, in the order they reached it; null
// for a member with none.
using natives_list = std::vector<const environment *>;

void add_natives(natives_list &list, const environment *natives) {
  if (std::find(list.begin(), list.end(), natives) == list.end())
    list.push_back(natives);
}

// The first natives in `list`, or null when no member that reached the scope has any.
const environment *first_natives(const natives_list &list) {
  const auto it = std::find_if(list.begin(), list.end(), [](const environment *n) { return n; });
  return it == list.end() ? nullptr : *it;
}

// Bind what every natives in `list` has (all of the first's, when it is alone); nothing when a
// member that reached the scope has none.
void bind_common_natives(environment &scope, const natives_list &list) {
  if (list.empty() || std::find(list.begin(), list.end(), nullptr) != list.end())
    return;
  bind_natives_in(scope, *list.front(), std::span<const environment *const>(list).subspan(1));
}

// rebind_natives' walk: each scope chain's outermost scope is found once (chain), and then (apply)
// gets the natives every member that reached it has, and extends what the first's extend (the
// shared stdlib scope). A decoded copy of a frozen scope (the stdlib's, the builtins') is one
// scope every member's chain ends at.
class natives_rebinder {
public:
  void chain(const environment_ptr &env, const environment_ptr &natives) {
    // A chain that reaches a scope already found (its frames share the global scope, say) stops
    // there: past it, once applied, is the natives' own outer scope, which must not be rebound
    // onto itself.
    environment *outermost = env.get();
    while (outermost && outermost->outer && !found_.count(outermost))
      outermost = outermost->outer.get();
    if (!outermost || (natives && outermost == natives.get()))
      return;
    const auto [it, fresh] = found_.try_emplace(outermost);
    if (fresh)
      order_.push_back(outermost);
    add_natives(it->second, natives.get()); // null: a member with none, which gets none of others'
  }

  void apply() {
    for (environment *scope : order_) {
      const natives_list &list = found_.at(scope);
      const environment *first = first_natives(list);
      if (!first)
        continue; // only members with no natives reached it: left as decoded
      bind_common_natives(*scope, list);
      scope->outer = first->outer;
    }
    order_.clear();
    found_.clear();
  }

  void frames(const std::vector<eval_frame> &stack, const environment_ptr &natives) {
    for (const eval_frame &f : stack) {
      chain(f.env, natives);
      chain(f.extra_env, natives);
    }
  }

  void member(const process &proc, const environment_ptr &natives) {
    chain(proc.state.global_env, natives);
    frames(proc.state.stack, natives);
    frames(proc.saved_stack, natives); // a running handler's interrupted program (MC.3)
  }

private:
  std::unordered_map<environment *, natives_list> found_;
  std::vector<environment *> order_;
};
} // namespace

void rebind_natives(evaluator_state &st, const environment_ptr &natives) {
  if (!natives)
    return;
  natives_rebinder rebind;
  rebind.chain(st.global_env, natives);
  rebind.frames(st.stack, natives);
  rebind.apply();
}

void rebind_natives(process &proc, const environment_ptr &natives) {
  if (!natives)
    return;
  natives_rebinder rebind;
  rebind.member(proc, natives);
  rebind.apply();
}

void rebind_natives(std::span<const process_ptr> members, std::span<const environment_ptr> natives,
                    std::span<const decoded_scope> scopes) {
  const environment_ptr none;
  const auto natives_of = [&](std::size_t i) -> const environment_ptr & {
    return i < natives.size() ? natives[i] : none;
  };
  // Each member's own global scope first: the environment a process ran with is its global scope
  // (create_state), so its natives were bound there, and a member whose natives are its own (an
  // intrinsics context of its own) gets them back there, not from a scope it shares with others.
  // A global scope members share (they ran with one environment) gets what all their natives have.
  std::unordered_map<environment *, natives_list> globals;
  std::vector<environment *> global_order;
  for (std::size_t i = 0; i < members.size(); ++i) {
    if (!members[i] || !members[i]->state.global_env)
      continue;
    const auto [it, fresh] = globals.try_emplace(members[i]->state.global_env.get());
    if (fresh)
      global_order.push_back(it->first);
    add_natives(it->second, natives_of(i).get());
  }
  for (environment *g : global_order)
    bind_common_natives(*g, globals.at(g));
  natives_rebinder rebind;
  for (std::size_t i = 0; i < members.size(); ++i)
    if (members[i])
      rebind.member(*members[i], natives_of(i));
  // Then every other scope the walk made (a closure in a value, a handler's, one another member
  // sent): its chain extends the natives of the member that first reached it.
  for (const decoded_scope &s : scopes)
    rebind.chain(s.env, natives_of(s.member));
  rebind.apply();
}

bool detail::keep_park(process &p, bool frame_waits) {
  // An await on an async call holds the call's handle (await_call's extra_vals[0]); a channel
  // await holds nil there. The call can't resume after a restore: step_await_call raises.
  const auto awaits_call = [&] {
    if (p.state.stack.empty())
      return false;
    const eval_frame &f = p.state.stack.back();
    return f.phase == eval_phase::await_call && !f.extra_vals.empty() && !f.extra_vals[0].is_nil();
  };
  if (!frame_waits)
    p.awaiting_frame = false; // no frame boundary to wait for: (await v) is identity there
  if (!p.recv_path)
    p.recv_deadline.reset();
  const bool parks = p.status == process_status::waiting && !awaits_call() &&
                     (p.recv_path || p.wake_time || p.awaiting_frame);
  if (!parks) {
    p.wake_time.reset();
    p.recv_path.reset();
    p.recv_deadline.reset();
    p.awaiting_frame = false;
  }
  return parks;
}

namespace {
// A holder is refused (design 5.8; gap G-16): its sections can't be carried to a restore. A
// waiter holds nothing; restored, it queues afresh.
void refuse_holder(const process &proc) {
  if (detail::lock_home::holds_locks(proc))
    throw std::runtime_error("snapshot: process " + std::to_string(proc.pid) +
                             " holds locks: " + detail::lock_home::describe_holds(proc));
}

// encode_process's body: `proc` at `node`, every value and scope as part of `w`'s walk.
void encode_process_impl(value_writer &w, cvc::state &node, const process &proc);
// decode_process's body: the process encode_process_impl wrote at `node`, read in the same order.
process_ptr decode_process_impl(part_reader &p, cvc::state &node);
} // namespace

void encode_process(cvc::state &node, const process &proc) {
  refuse_holder(proc);
  // One walk for the whole process: its state, signal handlers and exit values share the tables
  // under `node`, so what they share stays shared.
  node(ONE_WALK_KEY).value(std::string("1"));
  value_writer w(node, "snapshot: process " + std::to_string(proc.pid));
  encode_process_impl(w, node, proc);
}

void encode_family(cvc::state &node, std::span<const process *const> members,
                   std::span<const family_messages> pending,
                   std::span<const std::size_t> contexts) {
  for (const process *p : members)
    refuse_holder(*p);
  // Written into a node that holds an earlier snapshot, the tables would mix (a retry's members
  // after the first try's, new scope references into old entries).
  if (node.numChildren() > 0)
    throw std::invalid_argument("encode_family: the node is not empty");
  set_type(node, "family");
  // One walk for the whole family: what members share (a fork family's scopes and values, a list
  // one sent another) stays shared, and so does what a pending message shares with a member.
  node(ONE_WALK_KEY).value(std::string("1"));
  value_writer w(node, "snapshot");
  state_list processes(node("processes"));
  for (const process *p : members) {
    w.set_subject("snapshot: process " + std::to_string(p->pid));
    cvc::state &entry = processes.push_back();
    entry("pid").value(std::to_string(p->pid));
    if (const std::size_t i = processes.size() - 1; i < contexts.size())
      entry("context").value(std::to_string(contexts[i]));
    encode_process_impl(w, entry, *p);
  }
  w.set_subject("snapshot: a pending message");
  state_list keys(node("pending"));
  for (const family_messages &m : pending) {
    cvc::state &entry = keys.push_back();
    entry("key").value(m.key);
    w.set_part("on " + m.key);
    encode_value_list(w, entry("messages"), m.messages);
  }
}

decoded_family decode_family(cvc::state &node, exec_context *ctx) {
  if (get_type(node) != "family" || !one_walk_root(node))
    throw std::runtime_error("decode_family: not a family snapshot");
  value_reader r(ctx);
  part_reader p{r, &node};
  decoded_family out;
  if (has_child(node, "processes")) {
    state_list processes(node("processes"));
    for (std::size_t i = 0; i < processes.size(); ++i) {
      cvc::state &entry = processes.at(i);
      r.set_member(i);
      process_ptr proc = decode_process_impl(p, entry);
      const std::string pid = child_text(entry, "pid");
      proc->pid = pid.empty() ? -1 : static_cast<int>(std::strtol(pid.c_str(), nullptr, 10));
      out.members.push_back(std::move(proc));
      const std::string group = child_text(entry, "context");
      const std::size_t g = group.empty() ? i : std::strtoul(group.c_str(), nullptr, 10);
      out.contexts.push_back(g < processes.size() ? g : i);
    }
  }
  if (has_child(node, "pending")) {
    r.set_member(0); // a scope only a pending message reaches takes the first member's natives
    state_list keys(node("pending"));
    for (std::size_t i = 0; i < keys.size(); ++i) {
      cvc::state &entry = keys.at(i);
      family_messages m;
      m.key = child_text(entry, "key");
      if (has_child(entry, "messages"))
        m.messages = decode_value_list(p, entry("messages"));
      out.pending.push_back(std::move(m));
    }
  }
  out.scopes = r.scopes();
  return out;
}

namespace {
void encode_process_impl(value_writer &w, cvc::state &node, const process &proc) {
  set_type(node, "process");
  // A parked lock waiter's wait child keeps TIMEOUT as given; the snapshot writes what is left
  // of it, so a restore doesn't start the wait's time over (protocol 5.11).
  std::optional<frame_patch> patch;
  const std::vector<eval_frame> &stack = proc.state.stack;
  if (proc.lock_waiting && proc.lock_deadline && !stack.empty() &&
      stack.back().phase == eval_phase::await_call && stack.back().extra_lists.size() == 1 &&
      stack.back().extra_lists[0].size() == 3) {
    const double left =
        std::chrono::duration<double>(*proc.lock_deadline - std::chrono::steady_clock::now())
            .count();
    patch = frame_patch{stack.size() - 1, value_t(left > 0.0 ? left : 0.0)};
  }
  encode_state_impl(w, node("state"), proc.state, patch);
  node("name").value(proc.name);
  node("status").value(std::string(to_string(proc.status)));
  node("priority").value(std::to_string(proc.priority));
  // The floor (docs/STATE_EXEC_LOCKS.md 7.2), and whether a host gave it: unset on a process no
  // scheduler submitted, which reads it as its priority.
  if (proc.priority_floor) {
    node("priority_floor").value(std::to_string(*proc.priority_floor));
    node("priority_floor_explicit").value(std::string(proc.priority_floor_explicit ? "1" : "0"));
  }
  node("uid").value(proc.uid);
  node("gid").value(proc.gid);
  node("root_path").value(proc.root_path);
  node("owner").value(proc.owner);
  if (!proc.owner_root.empty()) // the root its scope is written from (process_scope)
    node("owner_root").value(proc.owner_root);
  node("parent_pid").value(std::to_string(proc.parent_pid));

  auto &limits = node("limits");
  limits("max_steps").value(std::to_string(proc.max_steps));
  limits("max_time").value(number_text(proc.max_time));
  limits("max_step_time").value(number_text(proc.max_step_time));
  limits("max_memory").value(std::to_string(proc.max_memory));
  limits("max_messages").value(std::to_string(proc.max_messages));
  limits("max_message_bytes").value(std::to_string(proc.max_message_bytes));
  limits("max_alloc_bytes").value(std::to_string(proc.max_alloc_bytes));
  limits("heap_check_steps").value(std::to_string(proc.heap_check_steps));
  if (proc.async_steps_per_cpu_ms)
    limits("async_steps_per_cpu_ms").value(number_text(*proc.async_steps_per_cpu_ms));

  // What it has used: its budgets go on from here after a restore.
  auto &used = node("used");
  auto &steps = used("steps");
  for (std::size_t k = 0; k < std::size(kStepKinds); ++k)
    steps(kStepKindKeys[k]).value(std::to_string(proc.state.stats.steps(kStepKinds[k])));
  used("accumulated_time").value(number_text(proc.accumulated_time));
  used("cpu_time_charged").value(number_text(proc.cpu_time_charged));
  used("message_count").value(std::to_string(proc.message_count));
  used("message_bytes").value(std::to_string(proc.message_bytes));
  used("heap_bytes").value(std::to_string(proc.heap_bytes));
  used("heap_measurements").value(std::to_string(proc.heap_measurements));
  // The steps and the allocation since its last measurement, which decide when the next is due:
  // restored, it measures at the step it would have, and takes the data steps it would have.
  used("heap_steps").value(std::to_string(proc.heap_steps));
  used("heap_alloc_bytes").value(std::to_string(proc.heap_alloc_bytes));
  used("async_calls").value(std::to_string(proc.async_calls));
  used("async_time").value(number_text(proc.async_time));
  used("async_cpu_time").value(number_text(proc.async_cpu_time));
  used("async_steps").value(std::to_string(proc.async_steps));

  if (!proc.signal_handlers.empty()) {
    std::vector<std::pair<std::string, value_t>> handlers(proc.signal_handlers.begin(),
                                                          proc.signal_handlers.end());
    w.write(node("signal_handlers"), make_dict(std::move(handlers)));
  }
  // A signal or watch handler that is running (MC.3): the program it interrupted, which
  // restore_from_signal puts back once the handler is done. Part of the walk, so the handler's
  // frames and the program's share their scopes and values.
  if (proc.in_signal_handler || proc.in_watch_handler) {
    auto &handler = node("handler");
    handler("kind").value(std::string(proc.in_signal_handler ? "signal" : "watch"));
    state_list frames(handler("saved_stack"));
    for (std::size_t i = 0; i < proc.saved_stack.size(); ++i) {
      w.set_part("interrupted frame " + std::to_string(i));
      encode_frame(w, frames.push_back(), proc.saved_stack[i]);
    }
    w.set_part(std::string());
    w.set_part("the interrupted result");
    w.write(handler("saved_result"), proc.saved_result);
    w.set_part(std::string());
  }
  // Watches and the signals and watch events waiting for it (MC.4). A watch is its handler (part
  // of the walk), its path and the value it last saw (a change made since is delivered after the
  // restore). Its root is the restoring scheduler's to pin again: the process's root there.
  if (!proc.watch_handlers.empty()) {
    std::vector<int> ids;
    ids.reserve(proc.watch_handlers.size());
    for (const auto &[id, entry] : proc.watch_handlers)
      ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    state_list watches(node("watches"));
    for (const int id : ids) {
      const process::watch_handler_entry &entry = proc.watch_handlers.at(id);
      auto &out = watches.push_back();
      out("id").value(std::to_string(id));
      out("path").value(entry.path);
      out("last_value").value(entry.last_value);
      w.write(out("handler"), entry.handler);
    }
  }
  if (proc.next_watch_id != 1)
    node("next_watch_id").value(std::to_string(proc.next_watch_id));
  if (!proc.pending_watch_events.empty()) {
    state_list events(node("watch_events"));
    for (const process::watch_event &e : proc.pending_watch_events)
      events.push_back().value(std::to_string(e.watch_id));
  }
  if (!proc.pending_signals.empty()) {
    state_list signals(node("pending_signals"));
    for (const std::string &sig : proc.pending_signals)
      signals.push_back().value(sig);
  }
  if (is_finished(proc.status)) {
    w.set_part("the exit value");
    w.write(node("exit_code"), proc.exit_code);
    if (proc.exit_error)
      node("exit_error").value(*proc.exit_error);
    if (proc.exit_exception)
      w.write(node("exit_exception"), *proc.exit_exception);
    w.set_part(std::string());
  }
  // The wait it is parked in (MC.3), which a scheduler's restore parks it in again
  // (detail::keep_park): the channel and its wait's count, the time left of a timed wait and of a
  // sleep, and a wait for the next frame. A lock wait has none: restored, it queues afresh. Nor
  // has a process parked inside a call that runs as deep-data work (a method send calls, apply,
  // map): its stack is written cut back to that call (encode_state_impl), which runs again after
  // the restore and parks again; a park kept for it would hand the message to the call's
  // arguments.
  if (proc.status == process_status::waiting && !waits_on_data_work(proc.state) &&
      (proc.recv_path || proc.recv_deadline || proc.wake_time || proc.awaiting_frame)) {
    const auto now = std::chrono::steady_clock::now();
    const auto left = [&](std::chrono::steady_clock::time_point t) {
      const double s = std::chrono::duration<double>(t - now).count();
      return number_text(s > 0.0 ? s : 0.0);
    };
    auto &park = node("park");
    if (proc.recv_path) {
      park("recv_path").value(*proc.recv_path);
      park("recv_seq").value(std::to_string(proc.recv_seq));
    }
    if (proc.recv_deadline)
      park("recv_left").value(left(*proc.recv_deadline));
    if (proc.wake_time)
      park("wake_left").value(left(*proc.wake_time));
    if (proc.awaiting_frame)
      park("awaiting_frame").value(std::string("1"));
  }
}
} // namespace

process_ptr decode_process(cvc::state &node, exec_context *ctx) {
  return decode_process(node, ctx, nullptr);
}

process_ptr decode_process(cvc::state &node, exec_context *ctx,
                           std::vector<decoded_scope> *scopes) {
  // The state, the signal handlers and the exit values are read in the order encode_process
  // wrote them, as one walk (or a walk each, from an older snapshot).
  value_reader r(ctx);
  part_reader p{r, one_walk_root(node)};
  process_ptr proc = decode_process_impl(p, node);
  if (scopes)
    *scopes = r.scopes();
  return proc;
}

namespace {
process_ptr decode_process_impl(part_reader &p, cvc::state &node) {
  process_ptr proc = make_process();
  proc->state = decode_state_impl(p, node("state"));
  proc->name = child_text(node, "name");
  proc->status = parse_process_status(child_text(node, "status"));
  proc->priority = static_cast<int>(std::strtol(child_text(node, "priority").c_str(), nullptr, 10));
  // A snapshot without a floor (older than it, or of a process no scheduler submitted) gets the
  // decoded priority as its floor, not an explicit one.
  proc->priority_floor =
      has_child(node, "priority_floor")
          ? static_cast<int>(std::strtol(child_text(node, "priority_floor").c_str(), nullptr, 10))
          : proc->priority;
  proc->priority_floor_explicit = child_text(node, "priority_floor_explicit") == "1";
  proc->uid = child_text(node, "uid");
  proc->gid = child_text(node, "gid");
  proc->root_path = child_text(node, "root_path");
  proc->owner = child_text(node, "owner");
  proc->owner_root = child_text(node, "owner_root");
  const std::string parent = child_text(node, "parent_pid");
  proc->parent_pid =
      parent.empty() ? -1 : static_cast<int>(std::strtol(parent.c_str(), nullptr, 10));

  if (has_child(node, "limits")) {
    auto &limits = node("limits");
    proc->max_steps = child_u64(limits, "max_steps");
    proc->max_time = child_double(limits, "max_time");
    proc->max_step_time = child_double(limits, "max_step_time");
    proc->max_memory = child_u64(limits, "max_memory");
    proc->max_messages = child_u64(limits, "max_messages");
    proc->max_message_bytes = child_u64(limits, "max_message_bytes");
    if (has_child(limits, "max_alloc_bytes"))
      proc->max_alloc_bytes = child_u64(limits, "max_alloc_bytes");
    if (has_child(limits, "heap_check_steps"))
      proc->heap_check_steps = static_cast<std::size_t>(child_u64(limits, "heap_check_steps"));
    if (has_child(limits, "async_steps_per_cpu_ms"))
      proc->async_steps_per_cpu_ms = child_double(limits, "async_steps_per_cpu_ms");
  }

  proc->state.stats.start();
  if (has_child(node, "used")) {
    auto &used = node("used");
    if (has_child(used, "steps")) {
      auto &steps = used("steps");
      for (std::size_t k = 0; k < std::size(kStepKinds); ++k)
        proc->state.stats.add_steps(kStepKinds[k], child_u64(steps, kStepKindKeys[k]));
    }
    proc->accumulated_time = child_double(used, "accumulated_time");
    proc->cpu_time_charged = child_double(used, "cpu_time_charged");
    proc->message_count = child_u64(used, "message_count");
    proc->message_bytes = child_u64(used, "message_bytes");
    proc->heap_bytes = child_u64(used, "heap_bytes");
    proc->heap_measurements = child_u64(used, "heap_measurements");
    proc->heap_steps = child_u64(used, "heap_steps"); // 0 in an older snapshot, as it was
    proc->heap_alloc_bytes = child_u64(used, "heap_alloc_bytes");
    proc->async_calls = child_u64(used, "async_calls");
    proc->async_time = child_double(used, "async_time");
    proc->async_cpu_time = child_double(used, "async_cpu_time");
    proc->async_steps = child_u64(used, "async_steps");
  }

  if (has_child(node, "signal_handlers")) {
    const value_t handlers = p.value(node("signal_handlers"));
    if (const auto *dp = std::get_if<dict_ptr>(&handlers.v); dp && *dp)
      for (const auto &[sig, handler] : **dp)
        proc->signal_handlers[sig] = handler;
  }
  if (has_child(node, "handler")) {
    auto &handler = node("handler");
    const std::string kind = child_text(handler, "kind");
    proc->in_signal_handler = kind == "signal";
    proc->in_watch_handler = kind == "watch";
    if (has_child(handler, "saved_stack")) {
      state_list frames(handler("saved_stack"));
      for (std::size_t i = 0; i < frames.size(); ++i)
        proc->saved_stack.push_back(decode_frame(p, frames.at(i)));
    }
    if (has_child(handler, "saved_result"))
      proc->saved_result = p.value(handler("saved_result"));
  }
  // Watches (MC.4): their roots are the restoring scheduler's to pin (restore()). The next watch id
  // stays above every restored one.
  const auto int_text = [](const std::string &s) {
    return static_cast<int>(std::strtol(s.c_str(), nullptr, 10));
  };
  if (has_child(node, "watches")) {
    state_list watches(node("watches"));
    for (std::size_t i = 0; i < watches.size(); ++i) {
      cvc::state &in = watches.at(i);
      const int id = int_text(child_text(in, "id"));
      process::watch_handler_entry entry;
      entry.path = child_text(in, "path");
      entry.last_value = child_text(in, "last_value");
      entry.handler = p.value(in("handler"));
      proc->watch_handlers[id] = std::move(entry);
      proc->next_watch_id = std::max(proc->next_watch_id, id + 1);
    }
  }
  if (has_child(node, "next_watch_id"))
    proc->next_watch_id =
        std::max(proc->next_watch_id, int_text(child_text(node, "next_watch_id")));
  if (has_child(node, "watch_events")) {
    state_list events(node("watch_events"));
    for (std::size_t i = 0; i < events.size(); ++i)
      proc->pending_watch_events.push_back({int_text(events.at(i).value())});
  }
  if (has_child(node, "pending_signals")) {
    state_list signals(node("pending_signals"));
    for (std::size_t i = 0; i < signals.size(); ++i)
      proc->pending_signals.push_back(signals.at(i).value());
  }
  if (has_child(node, "exit_code"))
    proc->exit_code = p.value(node("exit_code"));
  if (has_child(node, "exit_error"))
    proc->exit_error = node("exit_error").value();
  if (has_child(node, "exit_exception"))
    proc->exit_exception = p.value(node("exit_exception"));
  const auto now = std::chrono::steady_clock::now();
  proc->create_time = now;
  if (has_child(node, "park")) {
    auto &park = node("park");
    if (has_child(park, "recv_path")) {
      proc->recv_path = child_text(park, "recv_path");
      proc->recv_seq = child_u64(park, "recv_seq");
    }
    if (has_child(park, "recv_left"))
      proc->recv_deadline = detail::time_after(now, child_double(park, "recv_left"));
    if (has_child(park, "wake_left"))
      proc->wake_time = detail::time_after(now, child_double(park, "wake_left"));
    proc->awaiting_frame = child_text(park, "awaiting_frame") == "1";
  }
  return proc;
}
} // namespace

} // namespace cvc::state_exec

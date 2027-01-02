#include "builtin_class.h"
#include "closure_body.h"
#include "closure_natives.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h>
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/generator.h>
#include <cvc/state/state_exec/heap.h>
#include <cvc/state/state_exec/mesh_value.h> // mesh_counted_bytes
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/volume_value.h> // counted_bytes
#include <deque>
#include <optional>
#include <queue>
#include <random>
#include <span>
#include <type_traits>
#include <typeinfo>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace cvc::state_exec {

namespace {

// ---------------------------------------------------------------------------
// The object graph
// ---------------------------------------------------------------------------

// The reference-counted objects values point at. Strings, numbers and symbols live inside their
// value_t and are sized with whatever holds it. A native function is opaque, except the defclass
// natives (closure_natives.h), whose captures are edges. A frozen scope (the shared stdlib) is
// left out: it is never garbage and belongs to no process.
enum class node_kind : std::uint8_t { env, closure, list, dict, generator, data };

using dict_vector = std::vector<std::pair<std::string, value_t>>;

template <class F> void env_edge(const environment_ptr &e, F &f) {
  if (e && !e->frozen)
    f(node_kind::env, e);
}

// A visitor that is told of each evaluator_method native it passes (the isolation walk refuses
// one: it applies its method on the evaluator that made it). The collector's and the share job's
// visitors are not.
template <class F>
concept sees_evaluator_methods =
    requires(F &f, const detail::evaluator_method &m) { f.on_evaluator_method(m); };

// Call f(kind, shared_ptr) for each object `v` holds directly.
template <class F> void value_edges(const value_t &v, F &f) {
  std::visit(
      [&](const auto &x) {
        using T = std::decay_t<decltype(x)>;
        if constexpr (std::is_same_v<T, list_ptr>) {
          if (x)
            f(node_kind::list, x);
        } else if constexpr (std::is_same_v<T, dict_ptr>) {
          if (x)
            f(node_kind::dict, x);
        } else if constexpr (std::is_same_v<T, closure_ptr>) {
          if (x)
            f(node_kind::closure, x);
        } else if constexpr (std::is_same_v<T, generator_ptr>) {
          if (x)
            f(node_kind::generator, x);
        } else if constexpr (std::is_same_v<T, data_object_ptr>) {
          if (x)
            f(node_kind::data, x);
        } else if constexpr (std::is_same_v<T, native_fn>) {
          if (const auto *c = x.template target<detail::class_constructor>()) {
            if (c->cls_dict)
              f(node_kind::dict, c->cls_dict);
          } else if (const auto *i = x.template target<detail::class_inherited_method>()) {
            if (i->super_cls)
              f(node_kind::dict, i->super_cls);
          } else if (const auto *m = x.template target<detail::evaluator_method>()) {
            if constexpr (sees_evaluator_methods<F>)
              f.on_evaluator_method(*m);
            if (m->method)
              f(node_kind::closure, m->method);
          }
        }
      },
      v.v);
}

template <class F> void frame_edges(const eval_frame &fr, F &f) {
  value_edges(fr.expr, f);
  env_edge(fr.env, f);
  for (const value_t &v : fr.results)
    value_edges(v, f);
  for (const value_t &v : fr.extra_vals)
    value_edges(v, f);
  for (const std::vector<value_t> &l : fr.extra_lists)
    for (const value_t &v : l)
      value_edges(v, f);
  env_edge(fr.extra_env, f);
}

template <class F> void state_edges(const evaluator_state &st, F &f) {
  for (const eval_frame &fr : st.stack)
    frame_edges(fr, f);
  value_edges(st.result, f);
  value_edges(st.root_expr, f);
  env_edge(st.global_env, f);
  for (const auto &[name, macro] : st.user_macros)
    value_edges(macro.second, f);
}

// Call f(kind, shared_ptr) for each object the node `p` (of kind `k`) holds directly.
template <class F> void node_edges(node_kind k, const void *p, F &f) {
  switch (k) {
  case node_kind::env: {
    const auto &e = *static_cast<const environment *>(p);
    for (const auto &[name, v] : e.bindings)
      value_edges(v, f);
    env_edge(e.outer, f);
    break;
  }
  case node_kind::closure: {
    const auto &c = *static_cast<const closure *>(p);
    env_edge(c.env_snapshot, f);
    for (const value_t &v : c.body)
      value_edges(v, f);
    if (c.body_expr) // the (begin ...) of a body of several forms, if made
      f(node_kind::list, c.body_expr);
    break;
  }
  case node_kind::list:
    for (const value_t &v : *static_cast<const std::vector<value_t> *>(p))
      value_edges(v, f);
    break;
  case node_kind::dict:
    for (const auto &[key, v] : *static_cast<const dict_vector *>(p))
      value_edges(v, f);
    break;
  case node_kind::generator: {
    const auto &g = *static_cast<const generator *>(p);
    env_edge(g.evaluator.global_env(), f);
    state_edges(g.state, f);
    break;
  }
  case node_kind::data:
    if (const mesh_view *view = view_of(*static_cast<const data_object *>(p)))
      f(node_kind::data, view->mesh);
    break;
  }
}

// std::queue keeps its container protected; this reads it in place.
template <class T> const std::deque<T> &queue_items(const std::queue<T> &q) {
  struct access : std::queue<T> {
    static const std::deque<T> &items(const std::queue<T> &q) { return q.*&access::c; }
  };
  return access::items(q);
}

// Every reference a process holds directly: its roots.
template <class F> void process_edges(const process &p, F &f) {
  state_edges(p.state, f);
  for (const value_t &v : queue_items(p.inbox))
    value_edges(v, f);
  value_edges(p.exit_code, f);
  for (const auto &[name, v] : p.signal_handlers)
    value_edges(v, f);
  for (const eval_frame &fr : p.saved_stack)
    frame_edges(fr, f);
  value_edges(p.saved_result, f);
  for (const auto &[id, w] : p.watch_handlers)
    value_edges(w.handler, f);
}

// What state_edges leaves out that a state still holds: the exception no try caught, the last
// one converted from C++, and the forms of a script still being read (S3-Q2).
template <class F> void state_extra_edges(const evaluator_state &st, F &f) {
  if (st.uncaught)
    value_edges(*st.uncaught, f);
  value_edges(st.converted, f);
  if (st.reading)
    for (const value_t &v : st.reading->forms())
      value_edges(v, f);
}

// The isolation walk's roots of a process (S3-Q2): process_edges (the share job's roots, left as
// they are), its exception, and what state_edges leaves out.
template <class F> void isolation_roots(const process &p, F &f) {
  process_edges(p, f);
  if (p.exit_exception)
    value_edges(*p.exit_exception, f);
  state_extra_edges(p.state, f);
}

// ---------------------------------------------------------------------------
// Sizes: an estimate of the heap bytes each object owns (malloc's own overhead not counted)
// ---------------------------------------------------------------------------

constexpr std::size_t kControlBlock = 4 * sizeof(void *); // a shared_ptr's counts and vtable

// An empty string's capacity is its inline (SSO) capacity: anything over it is on the heap.
std::size_t string_heap(const std::string &s) {
  return s.capacity() > std::string().capacity() ? s.capacity() + 1 : 0;
}

std::size_t inline_heap(const value_t &v) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return string_heap(*s);
  if (const auto *b = std::get_if<bytes_value>(&v.v))
    return string_heap(b->data);
  if (const auto *y = std::get_if<symbol>(&v.v))
    return string_heap(y->name);
  return 0;
}

std::size_t values_bytes(const std::vector<value_t> &vs) {
  std::size_t n = vs.capacity() * sizeof(value_t);
  for (const value_t &v : vs)
    n += inline_heap(v);
  return n;
}

std::size_t frame_bytes(const eval_frame &fr) {
  std::size_t n = inline_heap(fr.expr) + values_bytes(fr.results) + values_bytes(fr.extra_vals);
  n += fr.extra_strs.capacity() * sizeof(std::string);
  for (const std::string &s : fr.extra_strs)
    n += string_heap(s);
  n += fr.extra_lists.capacity() * sizeof(std::vector<value_t>);
  for (const std::vector<value_t> &l : fr.extra_lists)
    n += values_bytes(l);
  return n;
}

std::size_t state_bytes(const evaluator_state &st) {
  std::size_t n = st.stack.capacity() * sizeof(eval_frame);
  for (const eval_frame &fr : st.stack)
    n += frame_bytes(fr);
  return n + inline_heap(st.result);
}

std::size_t node_bytes(node_kind k, const void *p) {
  switch (k) {
  case node_kind::env: {
    const auto &e = *static_cast<const environment *>(p);
    std::size_t n =
        sizeof(environment) + kControlBlock + e.bindings.bucket_count() * sizeof(void *);
    n += e.bindings.size() *
         (sizeof(std::pair<const std::string, value_t>) + 2 * sizeof(void *)); // the map's nodes
    for (const auto &[name, v] : e.bindings)
      n += string_heap(name) + inline_heap(v);
    return n;
  }
  case node_kind::closure: {
    const auto &c = *static_cast<const closure *>(p);
    std::size_t n = sizeof(closure) + kControlBlock + c.params.capacity() * sizeof(symbol);
    for (const symbol &s : c.params)
      n += string_heap(s.name);
    return n + values_bytes(c.body);
  }
  case node_kind::list:
    return sizeof(std::vector<value_t>) + kControlBlock +
           values_bytes(*static_cast<const std::vector<value_t> *>(p));
  case node_kind::dict: {
    const auto &d = *static_cast<const dict_vector *>(p);
    std::size_t n =
        sizeof(dict_vector) + kControlBlock + d.capacity() * sizeof(dict_vector::value_type);
    for (const auto &[key, v] : d)
      n += string_heap(key) + inline_heap(v);
    return n;
  }
  case node_kind::generator:
    return sizeof(generator) + kControlBlock +
           state_bytes(static_cast<const generator *>(p)->state);
  case node_kind::data:
    // A volume made for the program counts with its voxels, a mesh with its arrays; any other
    // payload is its host's.
    return sizeof(data_object) + kControlBlock +
           string_heap(static_cast<const data_object *>(p)->type_name) +
           counted_bytes(*static_cast<const data_object *>(p)) +
           mesh_counted_bytes(*static_cast<const data_object *>(p));
  }
  return 0;
}

// What a process holds in its own structures (frames, inbox, handlers), not in shared objects.
std::size_t process_own_bytes(const process &p) {
  std::size_t n = state_bytes(p.state) + inline_heap(p.exit_code) + inline_heap(p.saved_result);
  const std::deque<value_t> &inbox = queue_items(p.inbox);
  n += inbox.size() * sizeof(value_t);
  for (const value_t &v : inbox)
    n += inline_heap(v);
  n += p.saved_stack.capacity() * sizeof(eval_frame);
  for (const eval_frame &fr : p.saved_stack)
    n += frame_bytes(fr);
  return n;
}

// ---------------------------------------------------------------------------
// The census: what a set of roots reaches
// ---------------------------------------------------------------------------

// The nodes a set of roots reaches, each once, with its owner count (use_count) as it was found
// and the references to it from the roots and from the nodes found: the heap share job's
// discovery and the isolation walk's. The share job is sliced, so the process may run between its
// slices: it holds each node it finds (Holds), reading the count before it holds it. The walk
// runs in one go between steps, with no member stepping: it holds nothing and keys nodes by
// address (S3-Q2). `Extra` is what its user keeps per node.
template <bool Holds, class Extra> class heap_census {
public:
  struct node {
    node_kind kind;
    std::conditional_t<Holds, std::shared_ptr<void>, const void *> ptr;
    long owners;           // the use count when found, before the census held it
    std::size_t in = 0;    // references to it from the roots and the nodes found
    std::size_t roots = 0; // of which from the roots
    Extra x{};
    const void *get() const noexcept {
      if constexpr (Holds)
        return ptr.get();
      else
        return ptr;
    }
  };
  static constexpr std::size_t npos = static_cast<std::size_t>(-1);

  // A reference to `sp`, from a root or from a node found: its node is added when new. The node
  // and its index entry commit together: a bad_alloc leaves neither, so the index never names a
  // node past the end (no census outlives a throw today: its job or walk is dropped).
  template <class T> void add(node_kind k, const std::shared_ptr<T> &sp, bool from_root) {
    auto [it, inserted] = index_.try_emplace(sp.get(), nodes_.size());
    if (inserted) {
      const long owners = sp.use_count(); // read before the census holds it
      try {
        if constexpr (Holds)
          nodes_.push_back(node{k, std::shared_ptr<void>(sp), owners});
        else
          nodes_.push_back(node{k, sp.get(), owners});
      } catch (...) {
        index_.erase(it);
        throw;
      }
    }
    node &n = nodes_[it->second];
    ++n.in;
    if (from_root)
      ++n.roots;
  }

  // Visit the next node's edges, each a reference from it (edge(kind, sp)), and return its index;
  // npos once every node found has been visited.
  template <class F> std::size_t discover_next(F &edge) {
    if (cursor_ == nodes_.size())
      return npos;
    const std::size_t i = cursor_++;
    node_edges(nodes_[i].kind, nodes_[i].get(), edge);
    return i;
  }

  // The index of the node at `p`, or npos.
  std::size_t find(const void *p) const {
    auto it = index_.find(p);
    return it == index_.end() ? npos : it->second;
  }

  std::vector<node> &nodes() noexcept { return nodes_; }
  const std::vector<node> &nodes() const noexcept { return nodes_; }
  std::size_t size() const noexcept { return nodes_.size(); }
  std::unordered_map<const void *, std::size_t> take_index() { return std::move(index_); }

private:
  std::vector<node> nodes_;
  std::unordered_map<const void *, std::size_t> index_;
  std::size_t cursor_ = 0; // the next node discovery visits
};

// ---------------------------------------------------------------------------
// Measuring a share
// ---------------------------------------------------------------------------

// A process's share of what it reaches: each node's size x the fraction of its owners that are the
// process's. A root reference (a frame, a binding the process holds) gives 1 / owners; a node
// passes its fraction on to the nodes it holds, each edge giving fraction / (child's owners). The
// fractions are added in topological order (Kahn) once the discovery pass has counted each node's
// incoming references from this process; nodes left waiting (a cycle, or a graph that changed
// between slices) are taken as they are. The job holds every node it found, and subtracts that
// one reference when it reads a node's owner count.
class heap_share_job final : public data_job {
public:
  explicit heap_share_job(const process &p) : own_(static_cast<double>(process_own_bytes(p))) {
    // The roots, whole: the references the process holds directly.
    auto root = [this](node_kind k, const auto &sp) { census_.add(k, sp, /*from_root=*/true); };
    process_edges(p, root);
    // And the deep-data work it waits on, with what that work's jobs hold: a call that waits on
    // a call like it (a constructor whose init constructs again) piles them up.
    for (const pending_data_work *w = p.state.data_work.get(); w; w = w->outer.get()) {
      own_ += static_cast<double>(sizeof(pending_data_work) + kControlBlock);
      if (!w->job)
        continue;
      own_ += static_cast<double>(w->job->held_bytes());
      w->job->held_values([&](const value_t &v) {
        own_ += static_cast<double>(inline_heap(v));
        value_edges(v, root);
      });
    }
  }

  bool step(std::size_t budget) override {
    std::size_t visited = 0;
    const auto more = [&] { return budget == 0 || visited < budget; };
    auto found = [this](node_kind k, const auto &sp) { census_.add(k, sp, /*from_root=*/false); };
    while (phase_ == phase::discover && more()) {
      if (census_.discover_next(found) == census::npos) {
        start_propagating();
        break;
      }
      ++visited;
      ++nodes_; // data_job: nodes visited
    }
    std::vector<census::node> &graph = census_.nodes();
    while (phase_ == phase::propagate && more()) {
      if (ready_.empty()) {
        while (cursor_ < graph.size() && graph[cursor_].x.done)
          ++cursor_;
        if (cursor_ == graph.size()) {
          phase_ = phase::done;
          break;
        }
        ready_.push_back(cursor_); // waiting on references that never come: take it as it is
      }
      const std::size_t i = ready_.back();
      ready_.pop_back();
      if (graph[i].x.done)
        continue;
      graph[i].x.done = true;
      const double frac = std::min(1.0, graph[i].x.frac);
      share_ += frac * static_cast<double>(node_bytes(graph[i].kind, graph[i].get()));
      auto edge = [&](node_kind, const auto &sp) {
        const std::size_t c_at = census_.find(sp.get());
        if (c_at == census::npos)
          return; // appeared since discovery
        census::node &c = graph[c_at];
        if (c.x.done)
          return;
        c.x.frac += frac / owners_of(c);
        if (c.x.pending > 0 && --c.x.pending == 0)
          ready_.push_back(c_at);
      };
      node_edges(graph[i].kind, graph[i].get(), edge);
      ++visited;
      ++nodes_; // data_job: nodes visited
    }
    return phase_ == phase::done;
  }

  value_t result() override { return value_t{static_cast<int64_t>(std::llround(share_ + own_))}; }

private:
  struct share {
    std::size_t pending = 0; // references whose fraction has not arrived yet
    double frac = 0.0;
    bool done = false;
  };
  using census = heap_census<true, share>;
  enum class phase { discover, propagate, done };

  // A node's owners as the shares divide by them: its count when found, at least 1.
  static double owners_of(const census::node &n) {
    return static_cast<double>(std::max<long>(1, n.owners));
  }

  void start_propagating() {
    std::vector<census::node> &graph = census_.nodes();
    for (std::size_t i = 0; i < graph.size(); ++i) {
      census::node &n = graph[i];
      n.x.frac = static_cast<double>(n.roots) / owners_of(n);
      n.x.pending = n.in - n.roots;
      if (n.x.pending == 0)
        ready_.push_back(i);
    }
    std::reverse(ready_.begin(), ready_.end()); // roots first, in discovery order
    cursor_ = 0;
    phase_ = phase::propagate;
  }

  census census_;
  std::vector<std::size_t> ready_;
  phase phase_ = phase::discover;
  std::size_t cursor_ = 0;
  double share_ = 0.0;
  double own_;
};

// A registry's id: 64 random bits, never 0 (which means none is bound).
std::uint64_t new_registry_id() {
  std::random_device rd;
  for (;;) {
    const std::uint64_t id = (static_cast<std::uint64_t>(rd()) << 32) ^ rd();
    if (id != 0)
      return id;
  }
}

} // namespace

// ---------------------------------------------------------------------------
// Cycle registries: a group's, bound by its scheduler, else the thread's own (td 4.7)
// ---------------------------------------------------------------------------

namespace detail {
struct tracked_object {
  node_kind kind;
  std::weak_ptr<void> ptr;
  const void *raw;
};
} // namespace detail

struct cycle_registry {
  std::vector<detail::tracked_object> objects;
  std::unordered_map<const void *, std::size_t> index; // object -> its entry in `objects`
  std::size_t since_last = 0;                          // newly tracked since the last collection
  std::size_t survivors = 0;     // tracked objects alive after the last collection
  std::size_t last_examined = 0; // objects the last collection walked
  bool exit_pending = false;     // a process ended since the last collection
  std::chrono::steady_clock::time_point last_collection{};
  // Random, so a later registry at the same address (or in another app) doesn't take it up.
  const std::uint64_t id = new_registry_id();
  // The closure bodies this registry's closures share (closure_body.h).
  detail::body_slots bodies;

  // Drop the entries of dead objects, and a second entry at one address, with the index rebuilt
  // to match. What allocates comes first (which entries stay, and their index, in a map of its
  // own), so a bad_alloc leaves both as they were; the commit moves entries within `objects` and
  // swaps the index in, allocating nothing.
  void compact() {
    const std::size_t n = objects.size();
    std::vector<char> keep(n, 0);
    std::size_t live = 0;
    for (std::size_t i = 0; i < n; ++i)
      if (!objects[i].ptr.expired()) {
        keep[i] = 1;
        ++live;
      }
    std::unordered_map<const void *, std::size_t> fresh;
    fresh.reserve(live);
    std::size_t at = 0;
    for (std::size_t i = 0; i < n; ++i)
      if (keep[i] && !fresh.try_emplace(objects[i].raw, at++).second) {
        keep[i] = 0;
        --at;
      }
    at = 0;
    for (std::size_t i = 0; i < n; ++i)
      if (keep[i]) {
        if (at != i)
          objects[at] = std::move(objects[i]);
        ++at;
      }
    objects.erase(objects.begin() + static_cast<std::ptrdiff_t>(at), objects.end());
    index.swap(fresh);
  }
};

namespace {

using detail::tracked_object;

constexpr std::size_t kMinCollectionGrowth = 256;

template <class T> void track_in(cycle_registry &r, node_kind k, const std::shared_ptr<T> &p) {
  if (auto it = r.index.find(p.get()); it != r.index.end()) {
    tracked_object &t = r.objects[it->second];
    if (!t.ptr.owner_before(p) && !p.owner_before(t.ptr))
      return; // already tracked (a closure made in a loop over one scope, a list appended to)
    t = tracked_object{k, std::weak_ptr<void>(p), p.get()}; // a dead object's address, reused
    ++r.since_last;
    return;
  }
  if (r.objects.size() >= 2 * (r.survivors + r.since_last) + 1024)
    r.compact(); // most entries died young: drop them before their (weak) control blocks pile up
  // The entry, then its index entry, taken back if that fails: the two commit together, so a
  // bad_alloc leaves `r` as it was (an index entry first, then a failed push, named a place one
  // past the end, which the next new object took, and a later track of the first took that
  // object's entry over).
  r.objects.push_back(tracked_object{k, std::weak_ptr<void>(p), p.get()});
  try {
    r.index.emplace(p.get(), r.objects.size() - 1);
  } catch (...) {
    r.objects.pop_back();
    throw;
  }
  ++r.since_last;
}

template <class T> void track(exec_context *ctx, node_kind k, const std::shared_ptr<T> &p) {
  if (!p || !ctx || !ctx->registry)
    return;
  // A kernel must not touch the heap.
  assert(!in_async_kernel(ctx) && "track: an async kernel tracked an object");
  track_in(*ctx->registry, k, p);
}

void clear_garbage(node_kind k, void *p) {
  switch (k) {
  case node_kind::env: {
    auto &e = *static_cast<environment *>(p);
    e.bindings.clear();
    e.outer.reset();
    break;
  }
  case node_kind::closure: {
    auto &c = *static_cast<closure *>(p);
    c.env_snapshot.reset();
    c.body.clear();
    c.body_expr.reset();
    break;
  }
  case node_kind::list:
    static_cast<std::vector<value_t> *>(p)->clear();
    break;
  case node_kind::dict:
    static_cast<dict_vector *>(p)->clear();
    break;
  case node_kind::generator: {
    auto &g = *static_cast<generator *>(p);
    g.state = evaluator_state{};
    g.native_step = nullptr;
    g.exhausted = true;
    break;
  }
  case node_kind::data:
    break;
  }
}

// A size_t setting from the tree; nullopt when missing, empty or not a plain decimal number.
std::optional<std::size_t> read_setting(cvc::state &root, const std::string &path) {
  const std::optional<std::string> value = detail::setting_value(root, path); // held (R0-mid)
  if (!value)
    return std::nullopt;
  const std::string &v = *value;
  std::size_t out = 0;
  const auto [end, ec] = std::from_chars(v.data(), v.data() + v.size(), out);
  if (v.empty() || ec != std::errc() || end != v.data() + v.size())
    return std::nullopt;
  return out;
}

} // namespace

// ---------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------

heap_options heap_options_from_state(cvc::state &root, const std::string &scheduler_id,
                                     const heap_options &base) {
  heap_options opts = base;
  const std::string suffix = ".limits.heap_check_steps";
  if (auto v = read_setting(root, std::string(scheduler::defaults_prefix) + suffix))
    opts.check_steps = *v;
  if (!scheduler_id.empty())
    if (auto v =
            read_setting(root, std::string(scheduler::sched_prefix) + "." + scheduler_id + suffix))
      opts.check_steps = *v;
  return opts;
}

std::unique_ptr<data_job> make_heap_share_job(const process &proc) {
  return std::make_unique<heap_share_job>(proc);
}

std::size_t measure_heap_share(const process &proc) {
  heap_share_job job(proc);
  while (!job.step(0)) {
  }
  return static_cast<std::size_t>(std::get<int64_t>(job.result().v));
}

std::size_t heap_remeasure_bytes(std::size_t last_measured) {
  return std::max<std::size_t>(std::size_t{64} << 10, last_measured / 2);
}

void heap_after_step(process &proc, std::size_t allocated, uint64_t state_bytes_used) {
  evaluator_state &st = proc.state;
  if (st.heap_measured) {
    proc.heap_bytes = *st.heap_measured;
    st.heap_measured.reset();
    proc.heap_measuring = false;
    proc.heap_alloc_bytes = 0;
    proc.heap_steps = 0;
    ++proc.heap_measurements;
    return;
  }
  if (!proc.measures_heap()) // its own limit, or its frame account's (an Ariadne mount's)
    return;
  proc.heap_alloc_bytes += allocated;
  ++proc.heap_steps;
  if (proc.heap_measuring) {
    // Until it finishes, a measurement is the innermost work: if not, it was dropped with the
    // state it ran in (a signal, a restore).
    if (!st.data_work || st.data_work->what != pending_data_work::kind::heap_measure)
      proc.heap_measuring = false;
    return;
  }
  if (st.done || st.reading || st.stack.empty())
    return;
  if (!proc.heap_measure_due(state_bytes_used))
    return;
  // It waits on no frame: evaluation resumes at the top of the stack, as it was, so `base` and
  // `frame_args` are the whole stack and the top frame's values (a snapshot keeps all of them).
  // Started in the middle of other deep-data work (a call in flight, which a process can wait on
  // for as long as its budget lasts), it runs first, and that work goes on after it.
  auto work = std::make_shared<pending_data_work>();
  work->job = make_heap_share_job(proc);
  work->what = pending_data_work::kind::heap_measure;
  work->base = st.stack.size();
  work->frame_args = st.stack.back().results.size();
  work->outer = std::move(st.data_work);
  st.data_work = std::move(work);
  proc.heap_measuring = true;
}

void track_captured_env(exec_context *ctx, const environment_ptr &env) {
  if (env && !env->frozen)
    track(ctx, node_kind::env, env);
}

void track_mutated(exec_context *ctx, const list_ptr &list) { track(ctx, node_kind::list, list); }
void track_mutated(exec_context *ctx, const dict_ptr &dict) { track(ctx, node_kind::dict, dict); }

namespace {

// Collect `r`.
cycle_stats collect(cycle_registry &r) {
  cycle_stats stats;
  r.since_last = 0;
  r.exit_pending = false;
  r.last_collection = std::chrono::steady_clock::now();

  struct gc_node {
    node_kind kind;
    std::shared_ptr<void> hold;
    long owners;       // use count when found, less this collection's reference
    long internal = 0; // references to it from the nodes found
    bool live = false;
  };
  std::vector<gc_node> nodes;
  std::unordered_map<const void *, std::size_t> index;

  // The candidates: tracked objects still alive, once each. The entries stay as they are until
  // the compaction at the end, so a bad_alloc on the way leaves them and their index as they were
  // (they were replaced here, with the index rebuilt only at the end: a failure in between left
  // it naming the old places).
  for (const tracked_object &t : r.objects) {
    std::shared_ptr<void> p = t.ptr.lock();
    if (!p || !index.try_emplace(p.get(), nodes.size()).second)
      continue;
    const long owners = p.use_count() - 1; // less `p`
    nodes.push_back(gc_node{t.kind, std::move(p), owners});
  }
  stats.candidates = nodes.size();

  // Everything they reach, and how many references each gets from the others.
  auto found = [&](node_kind k, const auto &sp) {
    auto [it, inserted] = index.try_emplace(sp.get(), nodes.size());
    if (inserted) {
      const long owners = sp.use_count(); // read before this collection holds it
      nodes.push_back(gc_node{k, std::shared_ptr<void>(sp), owners});
    }
    ++nodes[it->second].internal;
  };
  for (std::size_t i = 0; i < nodes.size(); ++i) {
    void *p = nodes[i].hold.get();
    node_edges(nodes[i].kind, p, found);
  }
  stats.examined = nodes.size();

  // Held from outside (more owners than references among the nodes): live, with all it reaches.
  std::vector<std::size_t> stack;
  for (std::size_t i = 0; i < nodes.size(); ++i)
    if (nodes[i].owners > nodes[i].internal) {
      nodes[i].live = true;
      stack.push_back(i);
    }
  auto reach = [&](node_kind, const auto &sp) {
    auto it = index.find(sp.get());
    if (it != index.end() && !nodes[it->second].live) {
      nodes[it->second].live = true;
      stack.push_back(it->second);
    }
  };
  while (!stack.empty()) {
    const std::size_t i = stack.back();
    stack.pop_back();
    node_edges(nodes[i].kind, nodes[i].hold.get(), reach);
  }

  // The rest is garbage: clear it (its parts stay held here, so nothing frees mid-loop), then
  // let go, and it frees.
  for (gc_node &n : nodes)
    if (!n.live) {
      clear_garbage(n.kind, n.hold.get());
      ++stats.freed;
    }
  nodes.clear();

  r.compact(); // the entries of what died (the garbage with them) go, the index with them
  r.survivors = r.objects.size();
  r.last_examined = stats.examined;
  return stats;
}

} // namespace

cycle_stats collect_cycles(cycle_registry &r) { return collect(r); }

cycle_stats collect_cycles(exec_context &ctx) {
  if (ctx.data || !ctx.registry)
    return {}; // inside an evaluator step: native code may hold raw pointers into the heap
  return collect(*ctx.registry);
}

namespace {
// As many new objects as survived, and at least an eighth of what the last collection walked, so
// a collection's walk costs a bounded amount per object tracked since the one before.
bool grown_for_collection(const cycle_registry &r) {
  return r.since_last >= std::max({kMinCollectionGrowth, r.survivors, r.last_examined / 8});
}
// After an exit, a collection is due once anything was tracked, at most this often.
constexpr auto kExitCollectionThrottle = std::chrono::seconds(1);
} // namespace

bool cycle_collection_due(const cycle_registry &r) {
  if (grown_for_collection(r))
    return true;
  return r.exit_pending && r.since_last > 0 &&
         std::chrono::steady_clock::now() - r.last_collection >= kExitCollectionThrottle;
}

std::optional<std::chrono::steady_clock::time_point>
cycle_collection_due_at(const cycle_registry &r) {
  if (grown_for_collection(r))
    return std::chrono::steady_clock::time_point::min();
  if (r.exit_pending && r.since_last > 0)
    return r.last_collection + kExitCollectionThrottle;
  return std::nullopt;
}

void note_process_exit(cycle_registry &r) { r.exit_pending = true; }

std::size_t tracked_objects(const cycle_registry &r) { return r.objects.size(); }

// ---------------------------------------------------------------------------
// A group's registry (heap.h)
// ---------------------------------------------------------------------------

void cycle_registry_deleter::operator()(cycle_registry *r) const noexcept {
  if (!r)
    return;
  try {
    // Its owner frees it after its scheduler and envs, so no step of its group runs now, and
    // what it tracks is its group's alone (td 4.7): it is collected even from inside another
    // group's step.
    collect(*r);
  } catch (...) {
    // noexcept: what it still tracks goes untracked
  }
  delete r;
}

cycle_registry_ptr make_cycle_registry() { return cycle_registry_ptr(new cycle_registry); }

std::uint64_t cycle_registry_id(const cycle_registry &r) noexcept { return r.id; }

std::uint64_t cycle_registry_id(const exec_context *ctx) noexcept {
  return ctx && ctx->registry ? ctx->registry->id : 0;
}

detail::body_slots *detail::body_slots_of(exec_context &ctx) noexcept {
  return ctx.registry ? &ctx.registry->bodies : nullptr;
}

bool exit_pending_for_test(const cycle_registry &r) { return r.exit_pending; }

std::size_t tracked_since_collection(const cycle_registry &r) { return r.since_last; }

// ---------------------------------------------------------------------------
// The isolation walk (Stage 3, S3-Q2; td 4.3, 4.7, 4.15)
// ---------------------------------------------------------------------------

struct isolation_census::impl {
  std::unordered_map<const void *, std::size_t> index; // a node walked -> its kind in `kinds`
  std::vector<node_kind> kinds;
};
isolation_census::isolation_census() = default;
isolation_census::~isolation_census() = default;
isolation_census::isolation_census(isolation_census &&) noexcept = default;
isolation_census &isolation_census::operator=(isolation_census &&) noexcept = default;
std::size_t isolation_census::size() const noexcept { return impl_ ? impl_->kinds.size() : 0; }

struct moved_tracking::impl {
  std::vector<detail::tracked_object> entries;
};
moved_tracking::moved_tracking() = default;
moved_tracking::~moved_tracking() = default;
moved_tracking::moved_tracking(moved_tracking &&) noexcept = default;
moved_tracking &moved_tracking::operator=(moved_tracking &&) noexcept = default;
std::size_t moved_tracking::size() const noexcept { return impl_ ? impl_->entries.size() : 0; }

namespace {

using verdict = isolation_report::verdict;

// "a list", "an env".
std::string with_article(const char *kind) {
  const std::string k = kind && *kind ? kind : "object";
  return (std::strchr("aeiou", k[0]) ? "an " : "a ") + k;
}

const char *kind_name(node_kind k) {
  switch (k) {
  case node_kind::env:
    return "env";
  case node_kind::closure:
    return "closure";
  case node_kind::list:
    return "list";
  case node_kind::dict:
    return "dict";
  case node_kind::generator:
    return "generator";
  case node_kind::data:
    return "data object"; // named by kind_name(k, p)
  }
  return "object";
}

// A data_object the walk counts is a volume, a mesh or a view of one, which a program changes in
// place as it does a list, or else a lock form.
bool is_volume_or_mesh(node_kind k, const void *p) {
  return k == node_kind::data && kind_of(*static_cast<const data_object *>(p)) != data_kind::other;
}

const char *kind_name(node_kind k, const void *p) {
  if (k != node_kind::data)
    return kind_name(k);
  const char *kind = kind_name(kind_of(*static_cast<const data_object *>(p)));
  return kind ? kind : "lock form";
}

// What the walk makes of a data_object (S3-Q2), known as data_job.cpp's refused_object knows
// them (by type name, and by payload type): a lock wait, and a future whose call has an owner,
// never change group (refused_kind); an inline call's future is refused as opaque (below); a lock
// form holds its context's raw pointer, so it must be the members' own (counted like a node:
// `refusal` isolated), and so must a volume, a mesh or a view of one, which programs change in
// place: every crossing gives one an object of its own (own_object, data_kind.h). Any other is
// read-only by contract and shared across threads, its count racy, so it is never compared
// (skipped: kind null).
//
// An inline future: its call keeps its outcome, and every await of any handle to the call is
// given that same value, which the walk can't see. Counting the handle would not do: another
// process may have awaited the call and kept the outcome, then let its own handle go. So a member
// holding one is refused. The other way round needs nothing more: a member that kept an outcome
// the call still holds finds it with an owner more than its references (shared).
struct data_rule {
  const char *kind = nullptr;
  verdict refusal = verdict::isolated;
};
data_rule rule_of(const data_object &o) {
  const std::type_info &payload = o.payload.type();
  if (o.type_name == detail::kAwaitableType ||
      payload == typeid(std::shared_ptr<detail::awaitable>)) {
    const auto *a = boost::any_cast<std::shared_ptr<detail::awaitable>>(&o.payload);
    if (!a || !*a)
      return {}; // decoded from a snapshot: no call, no outcome
    if ((*a)->owner())
      return {"future", verdict::refused_kind};
    return {"inline future", verdict::opaque};
  }
  if (o.type_name == detail::kLockOpsType || payload == typeid(detail::lock_ops))
    return {"lock form", verdict::isolated};
  if (o.type_name == detail::kLockWaitType)
    return {"lock wait", verdict::refused_kind};
  return {kind_name(kind_of(o)), verdict::isolated};
}

// The walk's second pass, only on a refusal (S3-Q2): the route from the roots to `target` (a
// node's address, or an evaluator_method native's), breadth first along the walk's edges, each
// step labelled. A root is named by its field ("global_env", "frame 2 env", "inbox[0]",
// "signal handler 'x'", "exit_exception", "extra_roots[1]"); then an env's binding or a dict's key
// is ".name", a list's element "[i]", an env's outer ".(outer)", a closure's scope, body forms and
// (begin ...) ".(env)", ".(body)[i]" and ".(body)", a view's mesh ".(mesh)", a generator's scope
// ".(global_env)" and its state ".(state) " and a root's name: "global_env.acc[3]",
// "inbox[0].payload". The roots are seeded in this order, which breaks ties between routes of one
// length: global_env, result,
// root_expr, the frames, the macros, the inbox, exit_code, the signal handlers, the saved frames,
// saved_result, the watch handlers, exit_exception, uncaught, converted, the script's forms. So a
// scope that is both the global env and frame 0's is named through "global_env".
class path_finder {
public:
  explicit path_finder(const void *target) : target_(target) {}

  // Whether `p`'s roots (isolation_roots) reach the target.
  bool from_process(const process &p) {
    state(p.state, kRoot, "");
    const std::deque<value_t> &inbox = queue_items(p.inbox);
    for (std::size_t i = 0; i < inbox.size(); ++i)
      value(inbox[i], kRoot, "inbox[" + std::to_string(i) + "]");
    value(p.exit_code, kRoot, "exit_code");
    for (const auto &[name, v] : p.signal_handlers)
      value(v, kRoot, "signal handler '" + name + "'");
    for (std::size_t i = 0; i < p.saved_stack.size(); ++i)
      frame(p.saved_stack[i], kRoot, "saved frame " + std::to_string(i));
    value(p.saved_result, kRoot, "saved_result");
    for (const auto &[id, w] : p.watch_handlers)
      value(w.handler, kRoot, "watch handler " + std::to_string(id));
    if (p.exit_exception)
      value(*p.exit_exception, kRoot, "exit_exception");
    state_extras(p.state, kRoot, "");
    return drain();
  }

  // Whether `values` (roots named `name`[i]) reach the target.
  bool from_values(std::span<const value_t> values, const char *name) {
    for (std::size_t i = 0; i < values.size(); ++i)
      value(values[i], kRoot, std::string(name) + "[" + std::to_string(i) + "]");
    return drain();
  }

  std::string path() const {
    if (!found_)
      return {};
    std::vector<const std::string *> parts{&found_label_};
    for (std::size_t i = found_parent_; i != kRoot; i = steps_[i].parent)
      parts.push_back(&steps_[i].label);
    std::string out;
    for (auto it = parts.rbegin(); it != parts.rend(); ++it)
      out += **it;
    return out;
  }

private:
  static constexpr std::size_t kRoot = static_cast<std::size_t>(-1);
  struct step {
    node_kind kind;
    const void *p;
    std::size_t parent; // kRoot: a root
    std::string label;
  };

  void hit(std::size_t parent, const std::string &label) {
    found_ = true;
    found_parent_ = parent;
    found_label_ = label;
  }

  template <class T>
  void offer(node_kind k, const std::shared_ptr<T> &sp, std::size_t parent,
             const std::string &label) {
    if (found_)
      return;
    if (static_cast<const void *>(sp.get()) == target_)
      return hit(parent, label);
    if constexpr (std::is_same_v<T, data_object>)
      if (!view_of(*sp))
        return; // a leaf
    if constexpr (std::is_same_v<T, ordered_map>)
      if (detail::is_builtin_class(*sp))
        return; // skipped, as by the walk
    if (seen_.insert(sp.get()).second)
      steps_.push_back(step{k, sp.get(), parent, label});
  }

  void value(const value_t &v, std::size_t parent, const std::string &label) {
    if (found_)
      return;
    if (const auto *fn = std::get_if<native_fn>(&v.v))
      if (const auto *m = fn->target<detail::evaluator_method>();
          m && static_cast<const void *>(m) == target_)
        return hit(parent, label);
    auto edge = [&](node_kind k, const auto &sp) { offer(k, sp, parent, label); };
    value_edges(v, edge);
  }

  void env(const environment_ptr &e, std::size_t parent, const std::string &label) {
    if (e && !e->frozen)
      offer(node_kind::env, e, parent, label);
  }

  // frame_edges, labelled `at` + " expr", " env", ...
  void frame(const eval_frame &fr, std::size_t parent, const std::string &at) {
    value(fr.expr, parent, at + " expr");
    env(fr.env, parent, at + " env");
    for (std::size_t i = 0; i < fr.results.size(); ++i)
      value(fr.results[i], parent, at + " results[" + std::to_string(i) + "]");
    for (std::size_t i = 0; i < fr.extra_vals.size(); ++i)
      value(fr.extra_vals[i], parent, at + " extra_vals[" + std::to_string(i) + "]");
    for (std::size_t i = 0; i < fr.extra_lists.size(); ++i)
      for (std::size_t j = 0; j < fr.extra_lists[i].size(); ++j)
        value(fr.extra_lists[i][j], parent,
              at + " extra_lists[" + std::to_string(i) + "][" + std::to_string(j) + "]");
    env(fr.extra_env, parent, at + " extra_env");
  }

  // state_edges, labelled `at` + the field ("" for a process's own state, ".(state) " for a
  // generator's), in the seeding order above.
  void state(const evaluator_state &st, std::size_t parent, const std::string &at) {
    env(st.global_env, parent, at + "global_env");
    value(st.result, parent, at + "result");
    value(st.root_expr, parent, at + "root_expr");
    for (std::size_t i = 0; i < st.stack.size(); ++i)
      frame(st.stack[i], parent, at + "frame " + std::to_string(i));
    for (const auto &[name, macro] : st.user_macros)
      value(macro.second, parent, at + "macro '" + name + "'");
  }

  // state_extra_edges, labelled as state().
  void state_extras(const evaluator_state &st, std::size_t parent, const std::string &at) {
    if (st.uncaught)
      value(*st.uncaught, parent, at + "uncaught");
    value(st.converted, parent, at + "converted");
    if (st.reading) {
      const std::vector<value_t> &forms = st.reading->forms();
      for (std::size_t i = 0; i < forms.size(); ++i)
        value(forms[i], parent, at + "reading[" + std::to_string(i) + "]");
    }
  }

  // node_edges (and a generator's state_extra_edges), labelled.
  void expand(std::size_t i) {
    const node_kind k = steps_[i].kind;
    const void *p = steps_[i].p;
    switch (k) {
    case node_kind::env: {
      const auto &e = *static_cast<const environment *>(p);
      for (const auto &[name, v] : e.bindings)
        value(v, i, "." + name);
      env(e.outer, i, ".(outer)");
      break;
    }
    case node_kind::closure: {
      const auto &c = *static_cast<const closure *>(p);
      env(c.env_snapshot, i, ".(env)");
      for (std::size_t j = 0; j < c.body.size(); ++j)
        value(c.body[j], i, ".(body)[" + std::to_string(j) + "]");
      if (c.body_expr)
        offer(node_kind::list, c.body_expr, i, ".(body)");
      break;
    }
    case node_kind::list: {
      const auto &l = *static_cast<const std::vector<value_t> *>(p);
      for (std::size_t j = 0; j < l.size(); ++j)
        value(l[j], i, "[" + std::to_string(j) + "]");
      break;
    }
    case node_kind::dict:
      for (const auto &[key, v] : *static_cast<const dict_vector *>(p))
        value(v, i, "." + key);
      break;
    case node_kind::generator: {
      const auto &g = *static_cast<const generator *>(p);
      env(g.evaluator.global_env(), i, ".(global_env)");
      state(g.state, i, ".(state) ");
      state_extras(g.state, i, ".(state) ");
      break;
    }
    case node_kind::data:
      if (const mesh_view *view = view_of(*static_cast<const data_object *>(p)))
        offer(node_kind::data, view->mesh, i, ".(mesh)");
      break;
    }
  }

  bool drain() {
    while (!found_ && head_ < steps_.size())
      expand(head_++);
    return found_;
  }

  const void *target_;
  std::vector<step> steps_; // the breadth-first queue, kept for the route back
  std::size_t head_ = 0;
  std::unordered_set<const void *> seen_;
  bool found_ = false;
  std::size_t found_parent_ = kRoot;
  std::string found_label_;
};

// check_isolated's work (S3-Q2): a census of what the members reach, counted against use counts
// (counts) or met by the outsiders' walk (reach), and the path pass on a refusal.
class isolation_walk {
public:
  isolation_walk(std::span<const process *const> members, const isolation_options &opts)
      : opts_(opts) {
    for (const process *p : members) {
      assert(p && "check_isolated: a null member");
      if (p && !is_member(p))
        members_.push_back(p); // a member given twice is counted once
    }
  }

  isolation_report run() {
    isolation_report r;
    for (const process *p : members_) {
      // Between steps, with no member stepping: nothing else touches the counts (invariant G).
      assert(p->status != process_status::running && "check_isolated: a member is stepping");
      if (const char *kind = opaque_state(*p)) {
        r.what = verdict::opaque;
        r.kind = kind;
        r.pid = p->pid;
        return r;
      }
    }
    if (counts() && opts_.check_keep_alive)
      if (const process *p = keep_alive_held_outside()) {
        r.what = verdict::opaque;
        r.kind = "keep_alive";
        r.pid = p->pid;
        return r;
      }
    walk_members();
    r.nodes = census_.size();
    if (too_large_) {
      r.what = verdict::too_large;
      r.kind = "heap";
      r.pid = members_.size() == 1 ? members_[0]->pid : -1;
      return r;
    }
    for (const census::node &n : census_.nodes()) {
      if (refused_)
        break;
      // reach counts lock forms only
      if (counts() || (n.kind == node_kind::data && !is_volume_or_mesh(n.kind, n.get())))
        compare(n);
    }
    if (!refused_ && !counts())
      walk_outsiders();
    if (!refused_)
      return r;
    r.what = refused_->what;
    r.kind = refused_->kind;
    r.outsider = refused_->outsider;
    find_path(r, refused_->target);
    return r;
  }

  // The nodes walked, for take_tracking.
  std::unique_ptr<isolation_census::impl> take_census() {
    auto c = std::make_unique<isolation_census::impl>();
    c->kinds.reserve(census_.size());
    for (const census::node &n : census_.nodes())
      c->kinds.push_back(n.kind);
    c->index = census_.take_index();
    return c;
  }

private:
  struct no_extra {};
  using census = heap_census<false, no_extra>;

  // A reference the walk follows: from a root (or an extra root), or from a node found.
  struct edge {
    isolation_walk &w;
    bool from_root;
    template <class T> void operator()(node_kind k, const std::shared_ptr<T> &sp) {
      w.reach(k, sp, from_root);
    }
    void on_evaluator_method(const detail::evaluator_method &m) {
      w.refuse(verdict::refused_kind, "evaluator method", &m);
    }
  };

  struct refusal {
    verdict what;
    const char *kind;
    const void *target; // what the path pass looks for
    int outsider = -1;
  };

  bool counts() const noexcept { return opts_.how == isolation_options::mode::counts; }
  bool stopped() const noexcept { return refused_ || too_large_; }
  bool is_member(const process *p) const {
    return std::find(members_.begin(), members_.end(), p) != members_.end();
  }

  void refuse(verdict what, const char *kind, const void *target, int outsider = -1) {
    if (!refused_)
      refused_ = refusal{what, kind, target, outsider};
  }

  // A member's state the walk can't see into (S3-Q2), or null: data work (a heap measurement in
  // flight too, which refuses the move: S3a.0a), last owners a release backlog keeps, a host's
  // on_complete.
  static const char *opaque_state(const process &p) {
    if (p.state.data_work)
      return "data work";
    if (p.state.backlog && !p.state.backlog->empty())
      return "release backlog";
    if (p.on_complete)
      return "on_complete";
    return nullptr;
  }

  // counts, check_keep_alive: the member whose keep_alive (a spawned child's context, which the
  // walk can't see into) has more owners than the members holding it, or null.
  const process *keep_alive_held_outside() const {
    for (const process *p : members_) {
      if (!p->keep_alive)
        continue;
      long holders = 0;
      for (const process *q : members_)
        if (q->keep_alive == p->keep_alive)
          ++holders;
      if (p->keep_alive.use_count() > holders)
        return p;
    }
    return nullptr;
  }

  template <class T> void reach(node_kind k, const std::shared_ptr<T> &sp, bool from_root) {
    if (stopped())
      return;
    if constexpr (std::is_same_v<T, data_object>) {
      const data_rule rule = rule_of(*sp);
      if (!rule.kind)
        return;
      if (rule.refusal != verdict::isolated)
        return refuse(rule.refusal, rule.kind, sp.get());
    } else if constexpr (std::is_same_v<T, ordered_map>) {
      if (detail::is_builtin_class(*sp))
        return; // read-only, every group's (td 5 item 1)
    }
    census_.add(k, sp, from_root);
    if (opts_.max_nodes != 0 && census_.size() > opts_.max_nodes)
      too_large_ = true;
  }

  // The census: the members' roots and the extra roots, then what they reach.
  void walk_members() {
    edge from_root{*this, true};
    for (const process *p : members_)
      isolation_roots(*p, from_root);
    for (const value_t &v : opts_.extra_roots)
      value_edges(v, from_root);
    edge from_node{*this, false};
    while (!stopped()) {
      const std::size_t i = census_.discover_next(from_node);
      if (i == census::npos)
        break;
      if (census_.nodes()[i].kind == node_kind::generator)
        generator_extras(census_.nodes()[i].get(), from_node);
    }
  }

  // What node_edges leaves out of a generator's state, as of a process's.
  void generator_extras(const void *p, edge &from_node) {
    const evaluator_state &st = static_cast<const generator *>(p)->state;
    if (st.data_work)
      return refuse(verdict::opaque, "data work", p);
    if (st.backlog && !st.backlog->empty())
      return refuse(verdict::opaque, "release backlog", p);
    state_extra_edges(st, from_node);
  }

  // What a node someone else holds too is refused as: a lock form never changes group.
  static verdict held_outside(node_kind k, const void *p) {
    return k == node_kind::data && !is_volume_or_mesh(k, p) ? verdict::refused_kind
                                                            : verdict::shared;
  }

  // counts (and a lock form in either mode): as many owners as references from the members.
  void compare(const census::node &n) {
    const long refs = static_cast<long>(n.in);
    if (n.owners == refs)
      return;
    if (n.owners < refs) {
      // Fewer owners than references: the heap changed under the walk, which its caller rules
      // out (the members' token held, between steps). Refused; enforced builds stop here.
      if (detail::pump_owner_verification()) {
        std::fprintf(stderr,
                     "check_isolated: a %s has %ld owners and %zu references from the members: "
                     "the heap changed under the walk\n",
                     kind_name(n.kind, n.get()), n.owners, n.in);
        std::abort();
      }
      return refuse(verdict::shared, kind_name(n.kind, n.get()), n.get());
    }
    refuse(held_outside(n.kind, n.get()), kind_name(n.kind, n.get()), n.get());
  }

  // reach: what each outsider's roots reach, then outsider_values, breadth first, up to the first
  // node the members reach too. Its cost is the outsiders' heap.
  void walk_outsiders() {
    std::unordered_set<const void *> seen;
    std::vector<std::pair<node_kind, const void *>> queue;
    std::size_t head = 0;
    const void *met = nullptr;
    node_kind met_kind = node_kind::data;
    auto visit = [&](node_kind k, const auto &sp) {
      using T = std::remove_cvref_t<decltype(*sp)>;
      if (met)
        return;
      if (census_.find(sp.get()) != census::npos) {
        met = sp.get();
        met_kind = k;
        return;
      }
      if constexpr (std::is_same_v<T, data_object>)
        if (!view_of(*sp))
          return; // a leaf
      if constexpr (std::is_same_v<T, ordered_map>)
        if (detail::is_builtin_class(*sp))
          return;
      if (seen.insert(sp.get()).second)
        queue.emplace_back(k, sp.get());
    };
    const auto drain = [&] {
      while (!met && head < queue.size()) {
        const auto [k, p] = queue[head++];
        node_edges(k, p, visit);
        if (k == node_kind::generator)
          state_extra_edges(static_cast<const generator *>(p)->state, visit);
      }
    };
    int who = -1;
    for (const process *o : opts_.outsiders) {
      if (!o || is_member(o))
        continue;
      assert(o->status != process_status::running && "check_isolated: an outsider is stepping");
      who = o->pid;
      isolation_roots(*o, visit);
      drain();
      if (met)
        break;
    }
    if (!met) {
      who = -1;
      for (const value_t &v : opts_.outsider_values)
        value_edges(v, visit);
      drain();
    }
    if (met)
      refuse(held_outside(met_kind, met), kind_name(met_kind, met), met, who);
  }

  // The member whose roots reach `target`, and the route (the extra roots' when no member's do).
  void find_path(isolation_report &r, const void *target) const {
    path_finder f(target);
    for (const process *p : members_)
      if (f.from_process(*p)) {
        r.pid = p->pid;
        r.path = f.path();
        return;
      }
    if (f.from_values(opts_.extra_roots, "extra_roots"))
      r.path = f.path();
  }

  const isolation_options &opts_;
  std::vector<const process *> members_;
  census census_;
  std::optional<refusal> refused_;
  bool too_large_ = false;
};

} // namespace

std::string isolation_report::message() const {
  if (what == verdict::isolated)
    return {};
  const bool one = pid >= 0; // else no single member: "the members"
  std::string m = "move: " + (one ? "pid " + std::to_string(pid) : std::string("the members"));
  switch (what) {
  case verdict::shared:
    m += (one ? " shares " : " share ") + with_article(kind);
    if (outsider >= 0)
      m += " with pid " + std::to_string(outsider);
    break;
  case verdict::refused_kind:
    m += (one ? " holds " : " hold ") + with_article(kind);
    break;
  case verdict::opaque:
    m += std::string(one ? " has" : " have") + " opaque state: " + (kind ? kind : "unknown");
    break;
  case verdict::too_large:
    m += std::string(one ? " reaches" : " reach") + " more than " +
         std::to_string(nodes > 0 ? nodes - 1 : 0) + " nodes";
    break;
  case verdict::isolated:
    break;
  }
  if (!path.empty())
    m += " (" + path + ")";
  return m;
}

isolation_report check_isolated(std::span<const process *const> members,
                                const isolation_options &opts, isolation_census *out) {
  isolation_walk walk(members, opts);
  isolation_report r = walk.run();
  if (out) {
    if (r)
      out->impl_ = walk.take_census();
    else
      out->impl_.reset(); // nothing to take after a refusal
  }
  return r;
}

moved_tracking take_tracking(cycle_registry &from, const isolation_census &census) {
  moved_tracking moved;
  if (!census.impl_ || census.impl_->kinds.empty())
    return moved;
  const isolation_census::impl &c = *census.impl_;
  const auto walked = [&c](const void *p, node_kind k) {
    auto it = c.index.find(p);
    return it != c.index.end() && c.kinds[it->second] == k;
  };
  // The entries of live objects the census walked (an expired entry at a walked address is a dead
  // object's, whose address the walked one reused: left for compaction).
  std::vector<char> take(from.objects.size(), 0);
  std::size_t taken = 0;
  for (std::size_t i = 0; i < from.objects.size(); ++i) {
    const tracked_object &t = from.objects[i];
    if (walked(t.raw, t.kind) && !t.ptr.expired()) {
      take[i] = 1;
      ++taken;
    }
  }
  auto m = std::make_unique<moved_tracking::impl>();
  if (taken > 0) {
    // What allocates comes first (the entries' room, and the index of what stays, as compact()
    // builds it), so a bad_alloc leaves `from` as it was; the commit below allocates nothing
    // (C-8).
    const std::size_t n = from.objects.size();
    std::vector<tracked_object> kept;
    kept.reserve(n - taken);
    m->entries.reserve(taken);
    std::unordered_map<const void *, std::size_t> index;
    index.reserve(n - taken);
    for (std::size_t i = 0, at = 0; i < n; ++i)
      if (!take[i])
        index.emplace(from.objects[i].raw, at++);
    for (std::size_t i = 0; i < n; ++i)
      (take[i] ? m->entries : kept).push_back(std::move(from.objects[i])); // within capacity
    from.objects.swap(kept);
    from.index.swap(index);
    // They no longer survive here; since_last counts what was tracked, and stays.
    from.survivors -= std::min(from.survivors, taken);
  }
  // A slot holding a moved (begin ...) list would hand it to a closure the source makes next
  // (closure_body.h): two groups would share it.
  for (detail::body_slots::slot &s : from.bodies.slots)
    if (const std::shared_ptr<std::vector<value_t>> l = s.expr.lock();
        l && walked(l.get(), node_kind::list))
      s = detail::body_slots::slot{};
  moved.impl_ = std::move(m);
  return moved;
}

void retrack(cycle_registry &to, moved_tracking &&moved) {
  if (!moved.impl_)
    return;
  std::vector<tracked_object> &entries = moved.impl_->entries;
  // What each live entry becomes in `to`, as track_in decides it: nothing (tracked already), the
  // reuse of a dead object's entry at its address, or a new entry. What allocates comes first (the
  // new entries' index nodes, in a map of their own, and the room for them), so a bad_alloc leaves
  // `to` as it was and the entries in `moved`; the commit allocates nothing (C-8). (Unlike
  // track_in, it never compacts: that rebuilds the index.)
  enum class fate : std::uint8_t { skip, reuse, add };
  std::vector<fate> fates(entries.size(), fate::skip);
  std::unordered_map<const void *, std::size_t> added;
  std::size_t end = to.objects.size();
  for (std::size_t i = 0; i < entries.size(); ++i) {
    const tracked_object &t = entries[i];
    if (t.ptr.expired())
      continue; // gone: dropped
    if (auto it = to.index.find(t.raw); it != to.index.end()) {
      const tracked_object &there = to.objects[it->second];
      if (there.ptr.owner_before(t.ptr) || t.ptr.owner_before(there.ptr))
        fates[i] = fate::reuse; // a dead object's address, reused
      continue;
    }
    if (added.try_emplace(t.raw, end).second) {
      fates[i] = fate::add;
      ++end;
    }
  }
  to.objects.reserve(end);
  to.index.reserve(to.index.size() + added.size()); // so the merge below never rehashes
  for (std::size_t i = 0; i < entries.size(); ++i) {
    if (fates[i] == fate::skip)
      continue;
    if (fates[i] == fate::reuse)
      to.objects[to.index.find(entries[i].raw)->second] = std::move(entries[i]);
    else
      to.objects.push_back(std::move(entries[i])); // within capacity, at its place in `added`
    ++to.since_last;
  }
  to.index.merge(added); // moves the nodes over: no allocation
  moved.impl_.reset();
}

} // namespace cvc::state_exec

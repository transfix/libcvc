#include "function_spawn.h"      // a spawn verb's child from a function
#include "snapshot_intrinsics.h" // restore_options, register_snapshot_intrinsics

#include <algorithm> // §12 enforce_channel_policy: std::find over the declared/global channel lists
#include <array>
#include <boost/algorithm/string/trim.hpp>
#include <boost/date_time/posix_time/posix_time.hpp>
#include <boost/lexical_cast.hpp>
#include <boost/make_shared.hpp>
#include <boost/property_tree/json_parser/error.hpp>
#include <cassert>
#include <cctype> // msg-send: a content type's case
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h> // spawn-isolated's fallback note (app::log)
#include <cvc/core/exception.h> // read_only_error, for state-set-typed
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h> // async calls' futures, for await/await-all
#include <cvc/state/state_exec/async_scheduler.h> // ps: the caller's group, left out of its merge
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/data_job.h>
#include <cvc/state/state_exec/data_kind.h> // payload_type_name
#include <cvc/state/state_exec/detail/lock_home.h>
#include <cvc/state/state_exec/detail/priority.h>
#include <cvc/state/state_exec/detail/spawn_targets.h>
#include <cvc/state/state_exec/exceptions.h> // class_named
#include <cvc/state/state_exec/exec_router.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <cvc/state/state_exec/memory_tracker.h>
#include <cvc/state/state_exec/parser.h> // detail::read_number_text, for state-incr
#include <cvc/state/state_exec/process.h>
#include <cvc/state/state_exec/scheduler.h>
#include <cvc/state/state_exec/state_inspect.h> // SDK-8: state-info, state-set-typed
#include <cvc/state/state_exec/stdio_pump.h>    // IO-2: default_stdio_policy
#include <cvc/state/state_exec/value_cbor.h>    // msg-send: a value that is data, as CBOR
#include <cvc/state/state_json.h>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace cvc::state_exec {

namespace {

// ---------------------------------------------------------------------------
// helpers
// ---------------------------------------------------------------------------

void expect_exact(std::span<const value_t> args, size_t n, const char *name) {
  if (args.size() != n)
    throw std::runtime_error(std::string(name) + ": expected " + std::to_string(n) +
                             " argument(s), got " + std::to_string(args.size()));
}

void expect_min(std::span<const value_t> args, size_t n, const char *name) {
  if (args.size() < n)
    throw std::runtime_error(std::string(name) + ": expected at least " + std::to_string(n) +
                             " argument(s), got " + std::to_string(args.size()));
}

const std::string &as_string(const value_t &v, const char *name) {
  if (auto *s = std::get_if<std::string>(&v.v))
    return *s;
  throw std::runtime_error(std::string(name) + ": expected string, got " + v.type_name());
}

int64_t as_int(const value_t &v, const char *name) {
  if (auto *i = std::get_if<int64_t>(&v.v))
    return *i;
  throw std::runtime_error(std::string(name) + ": expected integer, got " + v.type_name());
}

double as_number(const value_t &v, const char *name) {
  if (auto *i = std::get_if<int64_t>(&v.v))
    return static_cast<double>(*i);
  if (auto *d = std::get_if<double>(&v.v))
    return *d;
  throw std::runtime_error(std::string(name) + ": expected number, got " + v.type_name());
}

// Coerce any DSL value to the string form the (string-typed) state tree stores. A string
// stores raw (NOT to_string's quoted form); scalars store their natural lexical form
// (10, 1.5, true/false — not to_string's #t/#f); a float stores the shortest text that reads
// back as it (1234567.5, not 1.23457e+06); nil empties the node. Compound values
// (list/dict) fall back to the readable to_string() — a structured payload should use
// state-data-set instead. This lets (state-set "n" 10) store "10" instead of throwing on
// a non-string value.
std::string coerce_state_string(const value_t &v) {
  if (auto *s = std::get_if<std::string>(&v.v))
    return *s;
  if (auto *i = std::get_if<int64_t>(&v.v))
    return std::to_string(*i);
  if (auto *d = std::get_if<double>(&v.v))
    return format_number_shortest(*d);
  if (auto *b = std::get_if<bool>(&v.v))
    return *b ? "true" : "false";
  if (v.is_nil())
    return std::string();
  return to_string(v); // list/dict/symbol/closure — readable fallback
}

// A scalar for an atomic native's compare or store (design 4.4): nil is "", so a nil `expected`
// matches an absent or empty node and a nil `new` empties it; a list or dict is a TypeError;
// anything else is coerce_state_string's text.
std::string atomic_scalar(const value_t &v, const char *name) {
  if (v.is_nil())
    return std::string();
  if (is_compound(v))
    throw dsl_error("TypeError", std::string(name) + ": expected a scalar, got " + v.type_name());
  return coerce_state_string(v);
}

// The text an atomic native compares or stores for `v`, whose atomic_scalar is `text`, on a node of
// type `type` (cvc::state::value_form, worked out under the node's mutex). A bool takes the form
// the node's type keeps it in when that type takes it, as typed <- writes it: 1 or 0 on a bool
// node, which so stays a bool. Anything else, and a bool on a node whose type doesn't take it, is
// `text`, which atomic_value_type makes text when it doesn't fit the type.
std::string atomic_text(const value_t &v, const std::string &text, const std::string &type) {
  if (!std::holds_alternative<bool>(v.v))
    return text;
  try {
    return typed_value_text(type, text);
  } catch (const std::exception &) { // not of the type: the node becomes text
    return text;
  }
}

void require_root(const intrinsics_context *ctx, const char *name) {
  if (!ctx->root)
    throw std::runtime_error(std::string(name) + ": no state root bound");
}

void require_sched(const intrinsics_context *ctx, const char *name) {
  if (!ctx->sched)
    throw std::runtime_error(std::string(name) + ": no scheduler bound");
}

// ---------------------------------------------------------------------------
// State tree intrinsics
// ---------------------------------------------------------------------------

// Pinned lookups (td 4.8, S0.md S0.4). The context's root_pins hold its root and every ancestor
// (pinned_root), and a walk holds the nodes below the root it passes, so no node an intrinsic uses
// can be freed under it by another thread's state-delete. A read keeps the node it returns (a leaf
// pin); a write or a walk up the parents (fullName(), a write's childChanged) keeps the chain.
using state_ptr = cvc::state::state_ptr;

// A chain kept past the call that made it (a data job's, a callback's, root_pins) is a
// cvc::pin_vector: it releases leaf first, as each node must die with its ancestors alive.
using cvc::pin_vector;

// root_pins for `ctx.root`: it and each ancestor, top first, walking parent() once. The host
// promises the root is alive when it assigns it, and so its ancestors are. Every live node is
// owned by a shared_ptr (the root by its app, a child by its parent), so each has
// shared_from_this(). The old pins go after the new ones are taken, leaf first.
void pin_root_chain(intrinsics_context &ctx) {
  pin_vector chain;
  for (const cvc::state *n = ctx.root; n; n = n->parent()) {
    cvc::state &node = const_cast<cvc::state &>(*n);
    assert(!node.weak_from_this().expired() && "pinned_root: a node being destroyed");
    chain.push_back(node.shared_from_this());
  }
  std::reverse(chain.begin(), chain.end());
  ctx.root_pins.swap(chain); // the old pins go with `chain`
}

// One hold on `pins` (root_pins: the tree's root .. a context's root), pointing at their last: what
// a scheduler keeps of a watch root a step gives it, which no host keeps alive (R0-mid). The whole
// chain is held, as a write under the root emits through it, and let go of leaf first.
state_ptr hold_chain(const pin_vector &pins) {
  return state_ptr(boost::make_shared<pin_vector>(pins), pins.back().get());
}

// The chain pins one intrinsic call holds to its end. They sit on a stack its context keeps
// (intrinsics_context::pin_scratch), popped back to where the call found it, so a call allocates
// nothing once the stack has grown (CTest's state_exec_bench_gates). Calls nest as frames do. A
// data job that writes after the call holds the root's chain itself (root_chain) and walks when
// it writes, on a stack of its own.
class chain_pins {
public:
  explicit chain_pins(std::vector<state_ptr> &stack) : stack_(stack), mark_(stack_.size()) {}
  ~chain_pins() {
    // One at a time: a node freed here may run a slot that makes a frame of its own.
    while (stack_.size() > mark_) {
      state_ptr last = std::move(stack_.back());
      stack_.pop_back();
    }
  }
  chain_pins(const chain_pins &) = delete;
  chain_pins &operator=(const chain_pins &) = delete;

  std::vector<state_ptr> *get() { return &stack_; }

private:
  std::vector<state_ptr> &stack_;
  std::size_t mark_;
};

namespace {
// The node a READ of `path` sees, held. A transparent link is the sanctioned cross-subtree channel
// (roadmap §7.8.3): a chrooted program cannot NAME anything outside its subtree, but the host may
// plant a transparent link node inside it whose target lies elsewhere (a "named hole"). A read
// sees through it on every hop, so "hole" reads the target and "hole.a" the target's child "a",
// matching what a write does (state::childThroughLinks + value(v) route through a writable link).
// A non-link, an opaque link, or a broken / cyclic / budget-exhausted transparent link stays put
// (the same fallback resolvedValue() documents). Null when a segment is absent. `pins`, when
// given, gets the chain below the root, for a caller that walks the node's parents.
state_ptr read_node(intrinsics_context *ctx, const std::string &path,
                    std::vector<state_ptr> *pins = nullptr) {
  return pinned_root(ctx).findThroughLinksShared(path, pins);
}

// The node a WRITE of `path` under `root` lands on, made when absent: through a writable
// transparent link on the target, through a read-only one on the link node's own (local) children.
// `pins` gets the chain below the root, which the write emits through.
state_ptr write_node(cvc::state &root, const std::string &path, std::vector<state_ptr> *pins) {
  return root.childThroughLinksShared(path, /*refuse_read_only=*/false, pins);
}

// The node at the physical `path` (state-delete's, expiry's and the channels' walk: not through
// links), held, or null; `pins` gets the chain below the root.
state_ptr find_node(intrinsics_context *ctx, const std::string &path,
                    std::vector<state_ptr> *pins = nullptr) {
  cvc::state &root = pinned_root(ctx);
  return root.findDescendantShared(ctx->root_pins.back(), path, pins);
}

// As find_node, making what is absent (operator()'s walk).
state_ptr make_node(intrinsics_context *ctx, const std::string &path,
                    std::vector<state_ptr> *pins) {
  cvc::state &root = pinned_root(ctx);
  return root.sharedChild(ctx->root_pins.back(), path, pins);
}

// The context's root chain, for a data job that writes after the call (the job holds it, td 4.8).
pin_vector root_chain(intrinsics_context *ctx) {
  pinned_root(ctx);
  return ctx->root_pins;
}
} // namespace

value_t intrinsic_state_get(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-get");
  require_root(ctx, "state-get");
  auto &path = as_string(args[0], "state-get");
  const state_ptr node = read_node(ctx, path);
  if (!node)
    return nil_value();
  return value_t(node->value());
}

value_t intrinsic_state_set(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 2, "state-set");
  require_root(ctx, "state-set");
  auto &path = as_string(args[0], "state-set");
  // Coerce the value to a string (state stores string-typed scalars) rather than
  // requiring the caller to pre-stringify — (state-set "n" 10) now stores "10". A
  // structured value should use state-data-set (the typed data() channel).
  if (is_compound(args[1])) {
    // A list or dict prints as a walk, a slice per step when the process slices deep data
    // ("Deep data on the executor"); the node is written once the whole string is ready, under
    // the root chain the job holds.
    return run_data_job(
        args.context(), make_print_job(args[1]),
        [roots = root_chain(ctx), path = path](value_t printed) {
          std::vector<state_ptr> stack;
          chain_pins pins(stack);
          write_node(*roots.back(), path, pins.get())->value(std::get<std::string>(printed.v));
          return nil_value();
        });
  }
  // childThroughLinks creates child nodes as needed
  chain_pins pins(ctx->pin_scratch);
  write_node(pinned_root(ctx), path, pins.get())->value(coerce_state_string(args[1]));
  return nil_value();
}

// The node an atomic native writes: `path` under the chroot, made when absent, its chain in `pins`.
// It must be the node a read sees, so a path through a read-only transparent link is refused
// (read_only_error) rather than taking the write on the link's own children.
state_ptr atomic_node(intrinsics_context *ctx, const std::string &path, chain_pins &pins) {
  return pinned_root(ctx).childThroughLinksShared(path, /*refuse_read_only=*/true, pins.get());
}

// (state-cas path expected new): #t when the value equalled `expected` and is now `new` (an equal
// `new` succeeds without writing), else #f. An absent node matches only a nil (or "") expected, and
// is made only then.
// Like state-swap and state-incr, a changed node keeps a type the new value still fits
// (atomic_value_type); otherwise it becomes text. A bool `expected` or `new` is compared and stored
// in the node's type's form (atomic_text): #t matches a bool node's 1, and #f stores its 0.
value_t intrinsic_state_cas(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 3, "state-cas");
  require_root(ctx, "state-cas");
  const auto &path = as_string(args[0], "state-cas");
  const std::string expected = atomic_scalar(args[1], "state-cas");
  const std::string desired = atomic_scalar(args[2], "state-cas");
  if (!read_node(ctx, path) && !expected.empty())
    return value_t(false);
  chain_pins pins(ctx->pin_scratch);
  return value_t(
      atomic_node(ctx, path, pins)
          ->compareAndSetValue(
              [&](const std::string &type) { return atomic_text(args[1], expected, type); },
              [&](const std::string &type) { return atomic_text(args[2], desired, type); },
              atomic_value_type));
}

// (state-swap path new): the value it replaced, nil when the node was absent or "".
// The node keeps a type the new value still fits (atomic_value_type); otherwise it becomes text. A
// bool is stored in the node's type's form (atomic_text): #t on a bool node stores 1, and the node
// stays a bool.
value_t intrinsic_state_swap(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 2, "state-swap");
  require_root(ctx, "state-swap");
  const auto &path = as_string(args[0], "state-swap");
  const std::string desired = atomic_scalar(args[1], "state-swap");
  chain_pins pins(ctx->pin_scratch);
  std::string old =
      atomic_node(ctx, path, pins)
          ->exchangeValue(
              [&](const std::string &type) { return atomic_text(args[1], desired, type); },
              atomic_value_type);
  return old.empty() ? nil_value() : value_t(std::move(old));
}

// (state-incr path [delta]): adds `delta` (default 1) to the node's number and returns the new one;
// (state-fetch-incr path [delta]) does the same and returns the number it held before (x++ on
// @path, where state-incr is ++x). An absent or empty node counts as 0. The node's text is read as
// a DSL number token (detail::read_number_text); anything else is a ValueError and the node is left
// as it was. An int plus an int stays an int (an overflow is an ArithmeticError); otherwise the sum
// is a float, stored in its shortest round-trip form. The node keeps a type the sum still fits
// (atomic_value_type): an int counter stays an int, and one bumped by 0.5 becomes text.
static value_t state_add(intrinsics_context *ctx, std::span<const value_t> args, const char *who,
                         bool fetch) {
  if (args.empty() || args.size() > 2)
    throw std::runtime_error(std::string(who) + ": expected 1 or 2 argument(s), got " +
                             std::to_string(args.size()));
  require_root(ctx, who);
  const auto &path = as_string(args[0], who);
  value_t delta(int64_t(1));
  if (args.size() == 2) {
    if (!std::holds_alternative<int64_t>(args[1].v) && !std::holds_alternative<double>(args[1].v))
      throw dsl_error("ValueError", std::string(who) + ": the delta must be a number, got " +
                                        args[1].type_name());
    delta = args[1];
  }
  value_t result, before; // the sum, and the number it was added to
  chain_pins pins(ctx->pin_scratch);
  const auto add = [&](const std::string &old) {
    value_t cur(int64_t(0));
    if (!old.empty()) {
      std::optional<value_t> number = detail::read_number_text(old);
      if (!number)
        throw dsl_error("ValueError", std::string(who) + ": not a number: '" + old + "'");
      cur = std::move(*number);
    }
    before = cur;
    const auto *a = std::get_if<int64_t>(&cur.v);
    const auto *b = std::get_if<int64_t>(&delta.v);
    if (a && b) {
      if ((*b > 0 && *a > std::numeric_limits<int64_t>::max() - *b) ||
          (*b < 0 && *a < std::numeric_limits<int64_t>::min() - *b))
        throw dsl_error("ArithmeticError", std::string(who) + ": integer overflow: " + old + " + " +
                                               std::to_string(*b));
      result = value_t(*a + *b);
      return std::to_string(*a + *b);
    }
    const double sum = as_number(cur, who) + as_number(delta, who);
    result = value_t(sum);
    return format_number_shortest(sum);
  };
  atomic_node(ctx, path, pins)->updateValue(add, atomic_value_type);
  return fetch ? before : result;
}

value_t intrinsic_state_incr(intrinsics_context *ctx, std::span<const value_t> args) {
  return state_add(ctx, args, "state-incr", false);
}

value_t intrinsic_state_fetch_incr(intrinsics_context *ctx, std::span<const value_t> args) {
  return state_add(ctx, args, "state-fetch-incr", true);
}

value_t intrinsic_state_children(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-children");
  require_root(ctx, "state-children");
  auto &path = as_string(args[0], "state-children");
  chain_pins pins(ctx->pin_scratch); // children() names them from fullName(), up the chain
  const state_ptr node = read_node(ctx, path, pins.get());
  if (!node)
    return make_list();
  auto names = node->children();
  std::vector<value_t> result;
  result.reserve(names.size());
  for (auto &n : names)
    result.emplace_back(n);
  return make_list(std::move(result));
}

value_t intrinsic_state_exists(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-exists");
  require_root(ctx, "state-exists");
  auto &path = as_string(args[0], "state-exists");
  return value_t(read_node(ctx, path) != nullptr);
}

// (state-child-names path): the names of the node's own children, in name order, read as
// state-get reads (SDK-8): one level, where state-children gives every descendant by its full
// path. An empty list when the node is absent.
value_t intrinsic_state_child_names(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-child-names");
  require_root(ctx, "state-child-names");
  auto &path = as_string(args[0], "state-child-names");
  const state_ptr node = read_node(ctx, path);
  if (!node)
    return make_list();
  std::vector<std::string> names = node->childNames();
  std::vector<value_t> result;
  result.reserve(names.size());
  for (std::string &n : names)
    result.emplace_back(std::move(n));
  return make_list(std::move(result));
}

// (state-info path): the node's record (SDK-8, state_inspect.h): its value and type, data type,
// comment, flags, properties, times, child count and link; nil when it is absent.
value_t intrinsic_state_info(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-info");
  require_root(ctx, "state-info");
  return state_info(pinned_root(ctx), as_string(args[0], "state-info"));
}

// (state-set-typed path text [type]): writes `text` as the node's own value type, keeping the type
// name, or as `type` when given (SDK-8, the inspector's write-back; state_inspect.h). Text that is
// not of the type is a ValueError, a read-only node a PermissionError, and neither writes. Returns
// the text stored.
value_t intrinsic_state_set_typed(intrinsics_context *ctx, std::span<const value_t> args) {
  if (args.size() < 2 || args.size() > 3)
    throw dsl_error("TypeError", "state-set-typed: expected 2 or 3 arguments, got " +
                                     std::to_string(args.size()));
  require_root(ctx, "state-set-typed");
  auto &path = as_string(args[0], "state-set-typed");
  const std::string text = atomic_scalar(args[1], "state-set-typed");
  const std::string type = args.size() == 3 ? as_string(args[2], "state-set-typed") : "";
  try {
    return value_t(state_set_typed(pinned_root(ctx), path, text, type));
  } catch (const cvc::read_only_error &e) {
    throw dsl_error("PermissionError", std::string("state-set-typed: ") + e.what());
  } catch (const std::invalid_argument &e) {
    throw dsl_error("ValueError", "state-set-typed: " + path + ": " + e.what());
  }
}

// (state-ref path): the node's value as its type says it is (a bool, an int, a float, else its
// text; state_inspect.h state_ref), nil when it is absent. What (ref seg ...) calls.
value_t intrinsic_state_ref(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-ref");
  require_root(ctx, "state-ref");
  return state_ref(pinned_root(ctx), as_string(args[0], "state-ref"));
}

// (state-put path value): writes `value` typed (state_inspect.h state_put_text: the node's type
// when the value fits it, else the value's own) and returns it. What (<- "a.b" value) and
// (<- (ref seg ...) value) call. A list or dict is a TypeError, a read-only node a
// PermissionError, and neither writes.
value_t intrinsic_state_put(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 2, "state-put");
  require_root(ctx, "state-put");
  auto &path = as_string(args[0], "state-put");
  try {
    state_put(pinned_root(ctx), path, args[1]);
  } catch (const cvc::read_only_error &e) {
    throw dsl_error("PermissionError", std::string("state-put: ") + e.what());
  } catch (const std::invalid_argument &e) {
    throw dsl_error("ValueError", "state-put: " + path + ": " + e.what());
  }
  return args[1];
}

value_t intrinsic_state_delete(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-delete");
  require_root(ctx, "state-delete");
  auto &path = as_string(args[0], "state-delete");
  // One node, unlinked from its parent (td 4.8, 5 item 3): no sweep of other expired nodes, and
  // the context's own root is never deleted (an empty path does nothing). The walk is physical,
  // so a link node is deleted, not its target.
  const std::string key = cvc::state::normalize_path(path);
  if (key.empty())
    return nil_value();
  const std::size_t dot = key.rfind(cvc::state::SEPARATOR[0]);
  if (dot == std::string::npos) {
    pinned_root(ctx).removeChild(key);
    return nil_value();
  }
  chain_pins pins(ctx->pin_scratch); // removeChild emits up the parent's chain
  if (const state_ptr parent = find_node(ctx, key.substr(0, dot), pins.get()))
    parent->removeChild(key.substr(dot + 1));
  return nil_value();
}

namespace {
// state-data-get's lookup of the reader's classes (DI-1): the class a name means in the
// environment of the frame that calls it, else (a call no frame makes) in the process's global
// environment. Held weakly: the frame waiting on the copy holds its environment, and the process
// its global one. The lookup runs in the job, in the reader's own steps.
class_lookup reader_classes(intrinsics_context *ctx, exec_context *cx) {
  environment_ptr env;
  if (cx && cx->call_env)
    env = *cx->call_env;
  else if (ctx && ctx->proc)
    env = ctx->proc->state.global_env;
  if (!env)
    return nullptr;
  return [weak = std::weak_ptr<environment>(env)](const std::string &name) -> dict_ptr {
    const environment_ptr at = weak.lock();
    return at ? class_named(at, name) : nullptr;
  };
}
} // namespace

value_t intrinsic_state_data_get(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 1, "state-data-get");
  require_root(ctx, "state-data-get");
  auto &path = as_string(args[0], "state-data-get");
  const state_ptr node = read_node(ctx, path);
  if (!node)
    return nil_value();
  auto d = node->data();
  if (d.empty())
    return nil_value();
  // If the payload is a DSL value_t (the shape state-data-set stores), return a DEEP COPY
  // so structured data round-trips transparently — (state-data-set "k" (list 1 2 3)) then
  // (state-data-get "k") yields (1 2 3) — WITHOUT aliasing the node's stored storage (a
  // returned list_ptr/dict_ptr would otherwise let a caller mutate persistent state in
  // place via append/set-nth, defeating the read-only contract). Genuine host data (any
  // other C++ type parked on the node) still comes back as a data_object. An object instance is
  // rebuilt with the reader's own class of its name, or is a plain dict (DI-1..DI-6).
  if (auto *v = boost::any_cast<value_t>(&d))
    return run_data_job(args.context(),
                        make_read_copy_job(*v, reader_classes(ctx, args.context())));
  // A RAW std::string blob on the data channel reads back as the DSL `bytes` type (opaque octets),
  // NOT an opaque data_object. That raw representation is what state-data-set stores for a `bytes`
  // value, what the `?data` URI channel writes (uri_state.cpp), and what the §13.9 HTTP cache parks
  // on a node — so a byte blob stays coherent across the resolver and state_exec (types.h: `bytes`
  // is opaque octets backed by std::string, the sanctioned home for HTTP octet-stream bodies).
  if (const std::string *s = boost::any_cast<std::string>(&d))
    return make_bytes(*s);
  // A volume or a mesh is named as the verbs that make one name it ("cvc::volume",
  // "cvc::geometry"); type-of names its kind (data_kind.h).
  auto obj = std::make_shared<data_object>();
  obj->payload = d;
  obj->type_name = payload_type_name(d);
  return value_t(std::move(obj));
}

namespace {
// A value state-data-set stores as it is, needing no copy (td 4.3): nil, a scalar, a string or a
// symbol. Keyed on the variant, so an empty list or dict is still copied, and so is every
// data_object: the copy shares an ordinary one and refuses the internal ones (a with-lock binding,
// a lock wait, an async call), at no cost beyond the check of its root.
bool stores_as_is(const value_t &v) {
  return v.is_nil() || std::holds_alternative<bool>(v.v) || std::holds_alternative<int64_t>(v.v) ||
         std::holds_alternative<double>(v.v) || std::holds_alternative<std::string>(v.v) ||
         std::holds_alternative<symbol>(v.v);
}
} // namespace

value_t intrinsic_state_data_set(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 2, "state-data-set");
  require_root(ctx, "state-data-set");
  auto &path = as_string(args[0], "state-data-set");
  // A `bytes` value (opaque octets) is stored as a RAW std::string on the data channel — the SAME
  // representation the `?data` URI channel (uri_state.cpp) and the §13.9 HTTP cache use — so a byte
  // blob written from the DSL is readable via state://…?data and a blob parked by the cache reads
  // back as `bytes` here (state-data-get, above).
  if (const bytes_value *b = std::get_if<bytes_value>(&args[1].v)) {
    chain_pins pins(ctx->pin_scratch);
    write_node(pinned_root(ctx), path, pins.get())->data(boost::any(b->data));
    return nil_value();
  }
  if (stores_as_is(args[1])) {
    chain_pins pins(ctx->pin_scratch);
    write_node(pinned_root(ctx), path, pins.get())->data(boost::any(args[1]));
    return nil_value();
  }
  // Anything else is stored as an isolating copy (td 4.3, 5 item 2): a list changed after it was
  // stored no longer changes what state-data-get returns, and nothing that runs code or holds a
  // process's state is stored, at any depth. A closure, native, generator, future, lock form or
  // lock wait is refused ("state-data-set: cannot store a closure (nested in a list)"): a stored
  // callable can outlive what it captures, and is an invocation channel around an allowlist. An
  // object instance is stored as its fields and its class's chain of names, never its methods
  // (copy_mode::store, DI-3). The copy is deep-data work charged to the writer, a slice per step
  // on a host; the node is written once, when the whole copy is made, so a refusal leaves it as it
  // was. The copy is the tree's and is never tracked by this thread's cycle registry.
  return run_data_job(
      args.context(), make_copy_job(args[1], copy_mode::store, "state-data-set"),
      [roots = root_chain(ctx), path = path](value_t copy) {
        std::vector<state_ptr> stack;
        chain_pins pins(stack);
        write_node(*roots.back(), path, pins.get())->data(boost::any(std::move(copy)));
        return nil_value();
      });
}

// ---------------------------------------------------------------------------
// A subtree as JSON, a slice at a time
// ---------------------------------------------------------------------------
//
// state-json and state-from-json are cvc::state::json() and json(j) run as data jobs: the walk
// over the subtree (state_json_writer) and the scan of the document (state_json_reader) do
// data.step_nodes units per scheduler step, counted against max_steps and max_time, and other
// processes run between the slices. Same code as cvc::state's, so the same document. A unit is
// a node visited or a value scanned, and one per 256 bytes (kDataNodeBytes) written or scanned.

namespace {

// A writable transparent link routes a write to its target, as state-set's value() does: the
// target, its chain added to `pins`. A chain that passes a link a write may not go through is
// refused, as value() refuses it (read_only_error, naming that link).
state_ptr write_through_link(state_ptr node, std::vector<state_ptr> &pins) {
  if (node && node->isLink() && node->linkMode() == cvc::state::link_mode::transparent &&
      node->linkWritable()) {
    cvc::state::link_resolution lr = node->resolveLink();
    if (lr.kind == cvc::state::link_resolution_kind::resolved && lr.target_owned) {
      if (!lr.read_only_hop.empty())
        lr = node->resolveWriteLink(); // throws, unless the chain writes through by now
      for (state_ptr &p : lr.target_pins)
        pins.push_back(std::move(p));
      return std::move(lr.target_owned);
    }
  }
  return node;
}

// The writer holds the nodes it has yet to visit by owning pointer: a node another process
// removes between slices is still written, as it was when its parent was snapshotted. A slice
// ends when its units are spent, a long value counting for its bytes. The text is held to the
// allocation limit as it grows.
class state_json_job final : public data_job {
public:
  explicit state_json_job(state_ptr node) : node_(std::move(node)), writer_(*node_) {}

  bool step(std::size_t budget) override {
    const std::size_t start = nodes_;
    const std::optional<std::size_t> limit = eval_alloc_limit(ctx_);
    bool done = false;
    while (!done && (budget == 0 || nodes_ - start < budget)) {
      done = writer_.step(budget == 0 ? 0 : 1);
      const std::size_t size = writer_.text().size();
      nodes_ = writer_.nodes() + size / kDataNodeBytes;
      if (limit && size > *limit)
        eval_alloc_check(ctx_, size, "state-json"); // throws
    }
    eval_alloc_note(ctx_, writer_.text().size() - noted_);
    noted_ = writer_.text().size();
    return done;
  }

  value_t result() override { return value_t(writer_.take()); }

private:
  state_ptr node_; // the subtree's top, read through its own storage only (a leaf pin)
  cvc::state_json_writer writer_;
  std::size_t noted_ = 0; // text bytes reported to heap accounting so far
};

// The reader checks the whole document before it sets anything, so a malformed one changes
// nothing even when the check spans many steps. A slice ends when its units are spent, a long
// string counting for its bytes. The job holds its target's chain, from the tree's root and
// through any link, for its whole life (td 4.8): every value it sets emits up that chain.
class state_from_json_job final : public data_job {
public:
  state_from_json_job(pin_vector pins, state_ptr node, std::string_view doc)
      : pins_(std::move(pins)), node_(std::move(node)), reader_(*node_, doc) {}

  bool step(std::size_t budget) override {
    const std::size_t start = nodes_;
    bool done = false;
    try {
      while (!done && (budget == 0 || nodes_ - start < budget)) {
        done = reader_.step(budget == 0 ? 0 : 1);
        nodes_ = reader_.values() + reader_.bytes() / kDataNodeBytes;
      }
    } catch (const boost::property_tree::json_parser::json_parser_error &e) {
      throw std::runtime_error("state-from-json: line " + std::to_string(e.line()) + ": " +
                               e.message());
    }
    return done;
  }

  value_t result() override { return nil_value(); }

  // The document was the call's argument: keep a copy once the job outlives the call.
  void own_inputs() override {
    doc_ = std::string(reader_.doc());
    reader_.rebind(doc_);
  }

private:
  // Declared first, so released last: the reader's hold and node_ (the target) go first, then
  // its chain, leaf first.
  pin_vector pins_;
  state_ptr node_;
  std::string doc_;
  cvc::state_json_reader reader_;
};

// ---------------------------------------------------------------------------
// A value as a subtree, a slice at a time
// ---------------------------------------------------------------------------
//
// (state-set-tree path value) writes a value of dicts, lists and scalars (what json-parse makes)
// as the subtree at `path`, so binds and `repeat:` can show it. A dict's keys and a list's indices
// name children; a scalar is a node's value, as state-set writes it (a float in its shortest
// round-trip form). A list's node holds its length, so `repeat: (state-get "feed.items")` repeats
// a widget per element and `feed.items.{i}.text` reads each; a dict's node holds "". The subtree
// is replaced: a child the value doesn't name is removed, with its subtree, and a node whose text
// is unchanged isn't written. The value is checked whole before anything is written, so one that
// can't be written changes nothing. A unit is an element checked or written, and a node removed.

// A key names one node of its own: not empty, no '.', and nothing a path's trim would drop.
bool names_a_node(const std::string &key) {
  return !key.empty() && key.find(cvc::state::SEPARATOR[0]) == std::string::npos &&
         boost::algorithm::trim_copy(key) == key;
}

// Whether `name` is an index of a list of `size` elements, as state-set-tree writes them.
bool is_index_below(const std::string &name, std::size_t size) {
  if (name.empty() || name.size() > 19 || (name.size() > 1 && name[0] == '0'))
    return false;
  std::size_t i = 0;
  for (const char c : name) {
    if (c < '0' || c > '9')
      return false;
    i = i * 10 + static_cast<std::size_t>(c - '0');
  }
  return i < size;
}

class state_set_tree_job final : public data_job {
public:
  // The node at `path` under the root (the back of `root_pins`, the context's root chain) is made
  // (or found, through a writable link) once the value has passed its check.
  state_set_tree_job(pin_vector root_pins, std::string path, value_t v)
      : pins_(std::move(root_pins)), path_(std::move(path)), root_(std::move(v)) {}
  // The open frames' nodes, deepest first, then the chain to the target, leaf first (pins_ is
  // declared first, so released last).
  ~state_set_tree_job() override {
    while (!open_.empty())
      open_.pop_back();
  }

  bool step(std::size_t budget) override {
    const std::size_t start = nodes_;
    while (budget == 0 || nodes_ - start < budget) {
      if (!started_) {
        started_ = true;
        visit(root_, writing_ ? target() : nullptr);
        continue;
      }
      if (open_.empty()) {
        if (writing_)
          return true;
        writing_ = true; // the check passed: the same walk again, writing
        started_ = false;
        continue;
      }
      eval_deadline_check(ctx_, "state-set-tree");
      frame &f = open_.back();
      const std::size_t i = f.next++;
      if (i >= f.size()) {
        on_path_.erase(f.id());
        open_.pop_back();
        continue;
      }
      ++nodes_;
      if (f.list) {
        const value_t &e = (*f.list)[i];
        visit(e, writing_ ? f.node->sharedChild(f.node, std::to_string(i))
                          : nullptr); // may push, invalidating f
      } else {
        const auto &[key, e] = (*f.dict)[i];
        if (!names_a_node(key))
          throw dsl_error("ValueError",
                          "state-set-tree: the key \"" + key +
                              "\" can't name a node (it is empty, has a '.' or space at an end)");
        visit(e, writing_ ? f.node->sharedChild(f.node, key) : nullptr); // may push, invalidating f
      }
    }
    return false;
  }

  value_t result() override { return nil_value(); }

  void held_values(const std::function<void(const value_t &)> &visit) const override {
    visit(root_);
  }

private:
  // A list or dict being walked, held by owning pointer and read by index, and (writing) its node.
  struct frame {
    list_ptr list;
    dict_ptr dict;
    std::size_t next = 0;
    cvc::state::state_ptr node;
    std::size_t size() const { return list ? list->size() : dict->size(); }
    const void *id() const {
      return list ? static_cast<const void *>(list.get()) : static_cast<const void *>(dict.get());
    }
  };

  // The node at path_, made when absent, as state-set's write finds it: through a writable link on
  // every hop (a read-only one keeps the walk on the link node's own children), the last hop
  // included, since the job writes the node's children as well as its text. The job holds the
  // chain from the tree's root down to it, and the links', for the rest of its life (td 4.8): the
  // nodes below it are held by the open frames.
  state_ptr target() {
    const state_ptr root = pins_.back();
    return write_through_link(
        root->childThroughLinksShared(path_, /*refuse_read_only=*/false, &pins_), pins_);
  }

  // Check `v`, and when writing, write it at `n`: a scalar's text, or a list's or dict's own
  // text, its stale children removed and its elements left for step().
  void visit(const value_t &v, state_ptr n) {
    frame f;
    std::string text;
    if (v.is_nil()) {
    } else if (const auto *b = std::get_if<bool>(&v.v)) {
      text = *b ? "true" : "false";
    } else if (const auto *i = std::get_if<int64_t>(&v.v)) {
      text = std::to_string(*i);
    } else if (const auto *d = std::get_if<double>(&v.v)) {
      text = format_number_shortest(*d);
    } else if (const auto *s = std::get_if<std::string>(&v.v)) {
      text = *s;
    } else if (const auto *l = std::get_if<list_ptr>(&v.v); l && *l) {
      f.list = *l;
      text = std::to_string(f.list->size());
    } else if (const auto *m = std::get_if<dict_ptr>(&v.v); m && *m) {
      f.dict = *m;
    } else {
      throw dsl_error("TypeError",
                      "state-set-tree: a " + v.type_name() + " has no place in the state tree");
    }
    const bool compound = f.list || f.dict;
    if (compound && open_.size() >= kJsonMaxDepth) // a level, empty or not, as json-parse counts
      throw dsl_error("ValueError", "state-set-tree: nested deeper than " +
                                        std::to_string(kJsonMaxDepth) + " levels");
    if (compound && f.size() > 0) {
      if (!on_path_.insert(f.id()).second)
        throw dsl_error("ValueError", std::string("state-set-tree: a ") +
                                          (f.list ? "list" : "dict") + " that contains itself");
    }
    if (n) {
      if (n->value() != text)
        n->value(text);
      remove_stale(*n, f);
      f.node = std::move(n);
    }
    if (compound && f.size() > 0)
      open_.push_back(std::move(f));
  }

  // Remove the children of `n` that the value written there doesn't name: all of them for a
  // scalar. Each is unlinked as state-delete unlinks a node, a unit apiece.
  void remove_stale(cvc::state &n, const frame &f) {
    const std::vector<std::string> names = n.childNames();
    if (names.empty())
      return;
    std::unordered_set<std::string_view> keys;
    if (f.dict)
      for (const auto &[k, e] : *f.dict)
        keys.insert(k);
    for (const std::string &name : names) {
      const bool named = f.list   ? is_index_below(name, f.list->size())
                         : f.dict ? keys.count(name) > 0
                                  : false;
      if (!named && n.removeChild(name))
        ++nodes_;
    }
  }

  pin_vector pins_; // the root's chain, then the target's (target())
  std::string path_;
  value_t root_;
  bool started_ = false;
  bool writing_ = false; // false: the check pass
  std::vector<frame> open_;
  std::unordered_set<const void *> on_path_; // the lists and dicts open now, for cycles
};

} // namespace

value_t intrinsic_state_json(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 1, "state-json");
  require_root(ctx, "state-json");
  auto &path = as_string(args[0], "state-json");
  state_ptr node = read_node(ctx, path);
  if (!node)
    return nil_value();
  return run_data_job(args.context(), std::make_unique<state_json_job>(std::move(node)));
}

value_t intrinsic_state_from_json(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 2, "state-from-json");
  require_root(ctx, "state-from-json");
  auto &path = as_string(args[0], "state-from-json");
  auto &doc = as_string(args[1], "state-from-json");
  pin_vector pins = root_chain(ctx);
  cvc::state &root = *pins.back();
  state_ptr node = write_through_link(write_node(root, path, &pins), pins);
  return run_data_job(args.context(),
                      std::make_unique<state_from_json_job>(std::move(pins), std::move(node), doc));
}

value_t intrinsic_state_set_tree(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 2, "state-set-tree");
  require_root(ctx, "state-set-tree");
  auto &path = as_string(args[0], "state-set-tree");
  // The root's subtree is everything the program can reach: replacing it is never what's meant.
  if (path.find_first_not_of(". \t\r\n") == std::string::npos)
    throw dsl_error("ValueError", "state-set-tree: an empty path would replace the whole tree");
  return run_data_job(args.context(),
                      std::make_unique<state_set_tree_job>(root_chain(ctx), path, args[1]));
}

value_t intrinsic_state_root_path(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "state-root-path");
  return value_t(ctx->root_path);
}

namespace {
// The process an intrinsic speaks for: the one the scheduler is stepping, as self-pid and
// budget-usage find it, else the context's own (a bare evaluator, a unit-test context). A host
// that runs programs on a shared scheduler (Ariadne's action and resident lanes) gives its context
// a placeholder process that never runs and no pid, so the resource readers and state-watch must
// not use those.
process *running_process(const intrinsics_context *ctx) {
  if (ctx->sched)
    if (const process_ptr &running = ctx->sched->current_process())
      return running.get();
  return ctx->proc.get();
}
int running_pid(const intrinsics_context *ctx) {
  if (ctx->sched && ctx->sched->current_pid() >= 0)
    return ctx->sched->current_pid();
  return ctx->pid;
}
} // namespace

value_t intrinsic_state_watch(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 2, "state-watch");
  require_root(ctx, "state-watch");
  auto &path = as_string(args[0], "state-watch");
  // args[1] is the handler expression (lambda or quoted form)
  value_t handler = args[1];

  // Navigate to the node (create if needed so we can watch it)
  const state_ptr node = make_node(ctx, path, nullptr);

  // Allocate a watch ID, on the process the handler belongs to
  process *self = running_process(ctx);
  if (!self)
    throw dsl_error("RuntimeError", "state-watch: no process to watch for");
  int watch_id = self->next_watch_id++;

  // Register the handler.  The scheduler polls watched paths each step
  // instead of using boost::signals2 (which segfaults on macOS).
  //
  // The watch keeps its own root, this context's (td 4.8, B13): `path` resolves under it, and the
  // scheduler's watch root, where it reads its settings and the async charge rate, stays the
  // host's (td 5 item 4). A chrooted context never moves it. An unchrooted one sets it only on a
  // scheduler that has none, as today (S0.md section 0, item 20): that makes the scheduler read
  // its settings there and gate its watches.
  const state_ptr root = ctx->root_pins.back(); // make_node pinned it
  if (ctx->sched) {
    if (ctx->root_path.empty() && !ctx->sched->watch_root())
      ctx->sched->set_watch_root(ctx->root, hold_chain(ctx->root_pins)); // kept (R0-mid)
    ctx->sched->register_watch_handler(running_pid(ctx), watch_id, handler, path, root);
  } else {
    // No-scheduler path (unit tests): record handler, initial value and root.
    self->watch_handlers[watch_id] = {handler, path, node->value(), root};
  }

  // Keep a local registry for unwatch; no signal connection needed.
  ctx->watches[watch_id] = {path, handler, []() {}};

  return value_t(static_cast<int64_t>(watch_id));
}

value_t intrinsic_state_unwatch(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-unwatch");
  int64_t watch_id = as_int(args[0], "state-unwatch");
  auto it = ctx->watches.find(static_cast<int>(watch_id));
  if (it == ctx->watches.end())
    return value_t(false);
  ctx->watches.erase(it);
  // Remove handler from the scheduler's process (or ctx->proc if no scheduler)
  if (ctx->sched)
    ctx->sched->unregister_watch_handler(running_pid(ctx), static_cast<int>(watch_id));
  else if (process *self = running_process(ctx))
    self->watch_handlers.erase(static_cast<int>(watch_id));
  return value_t(true);
}

// ---------------------------------------------------------------------------
// Scheduler intrinsics
// ---------------------------------------------------------------------------

// A spawned child's options from its parent's call (`who` names the intrinsic): its name and
// priority (args[1], args[2]), and as the parent gives them, its uid, owner, owner root, caps,
// parent, clamped priority and floor (design 7.2). `share_account`: the parent's frame account too
// (spawn); a spawn-isolated child has its own (S3-Q4). `clamped` says whether the priority was
// clamped, which the caller counts (note_priority_clamped) once the spawn goes ahead.
execute_options child_options(intrinsics_context *ctx, std::span<const value_t> args,
                              const char *who, bool share_account, bool &clamped) {
  execute_options opts;
  if (args.size() > 1)
    opts.name = as_string(args[1], who);
  if (args.size() > 2)
    opts.priority = static_cast<int>(as_int(args[2], who));
  opts.uid = ctx->uid;
  // A child keeps its parent's owner (design 7.2; td 5 item 6), so a host's kill_owner reaps it.
  const process_ptr &running = ctx->sched->current_process();
  const process *parent = running ? running.get() : ctx->proc.get();
  if (parent) {
    opts.owner = parent->owner;
    opts.owner_root = parent->owner_root;
    opts.stdio = parent->stdio; // IO-2: its stdin, stdout and stderr (spawn-opts overrides)
    if (share_account)
      opts.account = parent->account; // and its frame budget (an Ariadne mount's)
    // And its caps, each as the child's own, counted from nothing, as fork copies them: a capped
    // program can't leave its caps by spawning, and no argument of either spawn sets one. The
    // charge rate of its async calls too, which a cheaper rate would stretch max_steps by.
    // max_alloc_bytes and heap_check_steps are the tree's, as for any process the scheduler takes.
    opts.max_steps = parent->max_steps;
    opts.max_time = parent->max_time;
    opts.max_step_time = parent->max_step_time;
    opts.max_memory = parent->max_memory;
    opts.max_messages = parent->max_messages;
    opts.max_message_bytes = parent->max_message_bytes;
    opts.async_steps_per_cpu_ms = parent->async_steps_per_cpu_ms;
  }
  // Its parent, and its priority and floor (design 7.2). A host's spawn, with no process
  // stepping, is unchecked, as a host's calls are.
  opts.parent_pid = ctx->sched->current_pid();
  clamped = false;
  if (running) {
    const scheduling_policy policy = ctx->sched->policy();
    opts.priority = detail::clamp_spawn_priority(*running, opts.priority, policy, &clamped);
    // The child's floor is the parent's, or its granted priority when better, and a host's only
    // when the parent's is (a host's floor binds the child too). It is given when the parent's is
    // a host's, and else only where it differs from the granted priority under a priority policy,
    // which clamps anyway: under round_robin with no host floor a spawn stays unchecked at every
    // depth, as before, and a floor that is no host's stays so when the child moves (migration).
    const int floor = std::min(detail::floor_of(*running), opts.priority);
    if (running->priority_floor_explicit ||
        (floor != opts.priority && policy != scheduling_policy::round_robin)) {
      opts.priority_floor = floor;
      opts.priority_floor_explicit = running->priority_floor_explicit;
    }
  }
  return opts;
}

namespace {

// A spawn verb's program: program text, or a function the child calls (function_spawn.h).
struct spawn_source {
  const std::string *text = nullptr; // program text, or null
  const value_t *fn = nullptr;       // a function (a closure), or null
};

spawn_source source_of(const value_t &v, const char *who) {
  if (const auto *s = std::get_if<std::string>(&v.v))
    return {s, nullptr};
  if (detail::is_function_source(v))
    return {nullptr, &v};
  if (std::holds_alternative<native_fn>(v.v))
    throw std::runtime_error(std::string(who) +
                             ": expected program text or a function, got a native function (a "
                             "lambda that calls it is a function the child can run)");
  throw std::runtime_error(std::string(who) + ": expected program text or a function, got " +
                           v.type_name());
}

// The app a function child's copy is made in: the state root's, else the routing's.
cvc::app &copy_app(intrinsics_context *ctx, const char *who) {
  if (ctx->root)
    return ctx->root->context();
  if (exec_router *router = ctx->sched->app_router(); router && router->app())
    return *router->app();
  throw std::runtime_error(std::string(who) + ": a function's child needs an app (no state root)");
}

// The evaluation context a child of `ctx`'s scheduler runs in, whose registry tracks the closures
// its copy decodes: the scheduler's own, else the calling step's.
exec_context *child_eval_context(intrinsics_context *ctx, exec_context *calling) {
  scheduler_base &s = ctx->sched->resolved();
  if (auto *as = dynamic_cast<async_scheduler *>(&s))
    return &as->evaluation_context();
  if (auto *ss = dynamic_cast<scheduler *>(&s))
    return &ss->evaluation_context();
  return calling;
}

// A function child's call as bytes (function_spawn.h), made before anything is spawned, so a
// refusal starts nothing: `fn` with `args` (a list of its arguments, or null for none).
std::string function_call(intrinsics_context *ctx, exec_context *cx, const value_t &fn,
                          const value_t *args, bool isolated, const char *who) {
  if (args && !std::holds_alternative<list_ptr>(args->v))
    throw dsl_error("TypeError", std::string(who) +
                                     ": a function's args is the list of its arguments, got " +
                                     args->type_name());
  return detail::encode_function_call(copy_app(ctx, who), fn, args, isolated, eval_alloc_limit(cx),
                                      who);
}

// The base of the env spawn-isolated's fallback makes when the spawn context gives none (R3a F2):
// in a scheduler of an app's routing, the app's frozen builtins, which its groups extend and a
// spawn set's place() binds `args` over; else a frozen default environment of its own, as a bare
// scheduler's base is.
environment_ptr isolated_args_base(scheduler_base &sched) {
  if (exec_router *router = sched.app_router(); router && router->app())
    return frozen_builtins(*router->app());
  environment_ptr base = builtins::make_default_environment();
  base->frozen = true;
  return base;
}

// A function child's expression, its copy (`call`) decoded for `opts.env`, which it is given when
// the spawn context gave none: the builtins a child with no context runs over, as a restored
// process gets them.
value_t function_child(intrinsics_context *ctx, exec_context *cx, const std::string &call,
                       execute_options &opts, const char *who) {
  if (!opts.env)
    opts.env = environment::extend(isolated_args_base(ctx->sched->resolved()));
  return detail::decode_function_call(copy_app(ctx, who), call, opts.env,
                                      child_eval_context(ctx, cx));
}

} // namespace

// spawn's child once its options are made: from program text (`script`), or a function's call
// (`call`, function_call's bytes; `script` is then unused).
value_t spawn_with(intrinsics_context *ctx, exec_context *cx, const std::string *script,
                   const std::string *call, execute_options opts, bool clamped) {
  if (clamped)
    ctx->sched->note_priority_clamped();
  // The host's spawn context (td 4.15) gives the child an environment and a context of its own,
  // which the child's process keeps alive. Without one the child gets the bare builtins, unless
  // its stdio is bound: the bare builtins' print never reads a binding, so that child gets the
  // plain intrinsics' context (as spawn-isolated's child does), and its print goes where it was
  // sent.
  std::function<void(int)> spawned;
  const bool bound = opts.stdio && opts.stdio->any_bound();
  if (ctx->spawn_context || bound) {
    spawn_setup s = ctx->spawn_context ? ctx->spawn_context(*ctx) : make_spawn_context()(*ctx);
    opts.env = std::move(s.env);
    opts.keep_alive = std::move(s.context);
    opts.root_path = ctx->root_path;
    spawned = std::move(s.spawned);
  }
  int pid = call ? ctx->sched->execute(function_child(ctx, cx, *call, opts, "spawn"), opts)
                 : ctx->sched->execute(*script, opts);
  if (spawned && pid >= 0)
    spawned(pid);
  return value_t(static_cast<int64_t>(pid));
}

// (spawn source [name] [priority]): `source` is program text, or a function the child calls with
// no arguments (function_spawn.h).
value_t intrinsic_spawn(intrinsics_context *ctx, call_args args) {
  expect_min(args, 1, "spawn");
  require_sched(ctx, "spawn");
  const spawn_source src = source_of(args[0], "spawn");
  bool clamped = false;
  execute_options opts = child_options(ctx, args, "spawn", /*share_account=*/true, clamped);
  std::optional<std::string> call;
  if (src.fn)
    call = function_call(ctx, args.context(), *src.fn, nullptr, /*isolated=*/false, "spawn");
  return spawn_with(ctx, args.context(), src.text, call ? &*call : nullptr, std::move(opts),
                    clamped);
}

// IO-2: spawn-opts' and spawn-isolated-opts' options dict (IO-Q1 (a)): {stdio name priority},
// and args for spawn-isolated-opts, and for spawn-opts with a function (its arguments). Anything
// else raises: a misspelt option never passes unseen.
struct spawn_opts_given {
  const value_t *stdio = nullptr;
  std::optional<std::string> name;
  std::optional<int64_t> priority;
  const value_t *args = nullptr;
};

// `takes_args`: spawn-isolated-opts' options, or a function's (spawn_source::fn).
spawn_opts_given read_spawn_opts(const value_t &o, const char *who, bool takes_args) {
  const dict_ptr *d = std::get_if<dict_ptr>(&o.v);
  if (!d)
    throw dsl_error("TypeError",
                    std::string(who) + ": expected its options dict first, got " + o.type_name());
  spawn_opts_given out;
  if (*d)
    for (const auto &[k, v] : **d) {
      if (k == "stdio")
        out.stdio = &v;
      else if (k == "name")
        out.name = as_string(v, who);
      else if (k == "priority")
        out.priority = as_int(v, who);
      else if (k == "args" && takes_args)
        out.args = &v;
      else
        throw dsl_error("ValueError",
                        std::string(who) + ": unknown option '" + k + "' (it takes " +
                            (takes_args ? "stdio, name, priority and args"
                                        : "stdio, name and priority, and args with a function") +
                            ")");
    }
  return out;
}

// child_options' arguments from the options: (script [name] [priority]), as spawn's.
std::vector<value_t> spawn_opts_args(const value_t &script, const spawn_opts_given &o) {
  std::vector<value_t> args{script};
  if (o.name || o.priority)
    args.emplace_back(o.name.value_or(std::string()));
  if (o.priority)
    args.emplace_back(*o.priority);
  return args;
}

// (spawn-opts opts source) (IO-2): spawn with options. opts' "stdio" rebinds the child's names
// (parse_spawn_stdio); "name" and "priority" are spawn's; "args", with a function, its arguments.
value_t intrinsic_spawn_opts(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 2, "spawn-opts");
  require_sched(ctx, "spawn-opts");
  const spawn_source src = source_of(args[1], "spawn-opts");
  const spawn_opts_given o =
      read_spawn_opts(args[0], "spawn-opts", /*takes_args=*/src.fn != nullptr);
  const std::vector<value_t> cargs = spawn_opts_args(args[1], o);
  bool clamped = false;
  execute_options opts = child_options(ctx, cargs, "spawn-opts", /*share_account=*/true, clamped);
  if (o.stdio)
    opts.stdio = parse_spawn_stdio(ctx, *o.stdio, opts.stdio, "spawn-opts");
  std::optional<std::string> call;
  if (src.fn)
    call = function_call(ctx, args.context(), *src.fn, o.args, /*isolated=*/false, "spawn-opts");
  return spawn_with(ctx, args.context(), src.text, call ? &*call : nullptr, std::move(opts),
                    clamped);
}

namespace {

// spawn-isolated's copy of `args` (S3-Q4): make_copy_job's isolating copy, which drops the inner
// job as its result is taken. The copy job keeps every node it made in its memo until it goes,
// and the child is posted from `then`, while the job that ran it is still alive: a movable
// child's walk at its target (S3-Q15) would count the memo as an owner outside the child.
class isolated_args_job final : public data_job {
public:
  explicit isolated_args_job(value_t v)
      : inner_(make_copy_job(std::move(v), copy_mode::isolate, "spawn-isolated")) {}

  bool step(std::size_t budget) override {
    inner_->bind(ctx_);
    const bool done = inner_->step(budget);
    nodes_ = inner_->nodes();
    return done;
  }
  value_t result() override {
    value_t copy = inner_->result();
    inner_.reset(); // its memo's owners of the copy go now, before `then` posts it
    return copy;
  }
  void own_inputs() override {
    if (inner_)
      inner_->own_inputs();
  }
  void release_inputs(detail::release_backlog &backlog) noexcept override {
    if (inner_)
      inner_->release_inputs(backlog);
  }
  void held_values(const std::function<void(const value_t &)> &visit) const override {
    if (inner_)
      inner_->held_values(visit);
  }
  std::size_t held_bytes() const override {
    return sizeof(*this) + (inner_ ? inner_->held_bytes() : 0);
  }

private:
  std::unique_ptr<data_job> inner_;
};

// Log once per scheduler that spawn-isolated's children run in it (S3-Q4), as exec_group's notes
// are logged: through the app (level 2, interruption held off), else stderr.
void note_isolated_fallback(scheduler_base &sched, const std::string &owner) {
  if (!sched.first_isolated_fallback())
    return;
  const std::string text =
      "spawn-isolated: no spawn set for " +
      (owner.empty() ? std::string("an unowned caller") : "owner '" + owner + "'") +
      (sched.app_router() ? std::string() : std::string(" (a scheduler outside the routing)")) +
      ": its children run in the caller's scheduler, isolated but never moved (logged once per "
      "scheduler)";
  try {
    if (exec_router *router = sched.app_router(); router && router->app()) {
      boost::this_thread::disable_interruption hold;
      router->app()->log(2, text);
    } else {
      std::cerr << text << '\n';
    }
  } catch (...) {
  }
}

// spawn-isolated without a spawn set for the caller's owner (S3-Q4): the child runs in the
// caller's own scheduler, with the same copy of `args` and a fresh env as a set's child: its
// context from the caller's spawn context, else make_spawn_context()'s default (a set's children
// get that too, so the two give the same results, SI-1). Its account is its own, and it never
// moves (no rebind, whatever spawn_setup::movable says). A function's child (`call` not empty:
// function_call's bytes) runs its call, decoded for that env, in place of `script`.
int spawn_isolated_here(intrinsics_context *ctx, exec_context *cx, const std::string &script,
                        const std::string &call, execute_options opts, std::optional<value_t> args,
                        bool bound = false) {
  if (!bound)
    note_isolated_fallback(ctx->sched->resolved(), opts.owner);
  spawn_setup s = ctx->spawn_context ? ctx->spawn_context(*ctx) : make_spawn_context()(*ctx);
  opts.env = std::move(s.env);
  opts.keep_alive = std::move(s.context);
  opts.root_path = ctx->root_path;
  if (args) {
    // A spawn context may give no env (a plain spawn's child then runs over its scheduler's
    // base): `args` needs one, over the builtins plain spawn would give.
    if (!opts.env)
      opts.env = environment::extend(isolated_args_base(ctx->sched->resolved()));
    opts.env->set("args", std::move(*args));
  }
  const int pid =
      call.empty()
          ? ctx->sched->execute(script, opts)
          : ctx->sched->execute(function_child(ctx, cx, call, opts, "spawn-isolated"), opts);
  if (s.spawned && pid >= 0)
    s.spawned(pid);
  return pid;
}

} // namespace

// (spawn-isolated source [name] [priority] [args]) (td 4.13, 4.15; S3-Q4): a child as spawn makes
// one, with an account of its own and `args` (when given) bound as `args` in a fresh env, copied
// as state-data-set copies (the caller's data work: a closure at any depth raises before anything
// is drawn or posted, IS-4). With a spawn set for the caller's owner the set places it in one of
// its groups; without one it runs here. The pid comes back at once, or when the copy ends.
// A function `source` is called with `args` as its arguments instead, both in its copy
// (function_spawn.h), made at once.
// spawn-isolated's child once its options are made: placed by its owner's spawn set, else here,
// with `child_args` copied first (when given; never with a function, whose `call` holds them). A
// child bound to a channel (IO-2) runs here too: its keys are this group's, and a set would place
// it in another.
value_t spawn_isolated_with(intrinsics_context *ctx, exec_context *cx, const std::string *script,
                            std::string call, execute_options opts, bool clamped,
                            const value_t *child_args) {
  const bool bound = opts.stdio && (opts.stdio->in.k == stdio_slot::kind::channel ||
                                    opts.stdio->out.k == stdio_slot::kind::channel ||
                                    opts.stdio->err.k == stdio_slot::kind::channel);
  auto place = [ctx, cx, script = script ? *script : std::string(), call = std::move(call),
                opts = std::move(opts), clamped,
                bound](std::optional<value_t> copied) mutable -> value_t {
    if (clamped)
      ctx->sched->note_priority_clamped();
    exec_router *const router = ctx->sched->app_router();
    if (router && !opts.owner.empty() && !bound)
      if (const std::shared_ptr<detail::spawn_targets> set = router->spawn_targets_of(opts.owner))
        return value_t(static_cast<int64_t>(set->place(detail::spawn_request{
            std::move(script), std::move(opts), std::move(copied), ctx, std::move(call)})));
    return value_t(static_cast<int64_t>(
        spawn_isolated_here(ctx, cx, script, call, std::move(opts), std::move(copied), bound)));
  };
  if (!child_args)
    return place(std::nullopt);
  return run_data_job(
      cx, std::make_unique<isolated_args_job>(*child_args),
      [place = std::move(place)](value_t copy) mutable { return place(std::move(copy)); });
}

value_t intrinsic_spawn_isolated(intrinsics_context *ctx, call_args args) {
  expect_min(args, 1, "spawn-isolated");
  if (args.size() > 4)
    throw std::runtime_error("spawn-isolated: expected at most 4 argument(s), got " +
                             std::to_string(args.size()));
  require_sched(ctx, "spawn-isolated");
  const spawn_source src = source_of(args[0], "spawn-isolated");
  bool clamped = false;
  execute_options opts =
      child_options(ctx, args, "spawn-isolated", /*share_account=*/false, clamped);
  const value_t *child_args = args.size() < 4 ? nullptr : &args[3];
  std::string call;
  if (src.fn) {
    call = function_call(ctx, args.context(), *src.fn, child_args, /*isolated=*/true,
                         "spawn-isolated");
    child_args = nullptr; // in the call
  }
  return spawn_isolated_with(ctx, args.context(), src.text, std::move(call), std::move(opts),
                             clamped, child_args);
}

// (spawn-isolated-opts opts source) (IO-2): spawn-isolated with options: spawn-opts' and "args",
// bound as `args` in the child's fresh env (copied as spawn-isolated copies its fourth argument),
// or with a function, its arguments.
value_t intrinsic_spawn_isolated_opts(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 2, "spawn-isolated-opts");
  require_sched(ctx, "spawn-isolated-opts");
  const spawn_source src = source_of(args[1], "spawn-isolated-opts");
  const spawn_opts_given o = read_spawn_opts(args[0], "spawn-isolated-opts", /*takes_args=*/true);
  const std::vector<value_t> cargs = spawn_opts_args(args[1], o);
  bool clamped = false;
  execute_options opts =
      child_options(ctx, cargs, "spawn-isolated-opts", /*share_account=*/false, clamped);
  if (o.stdio)
    opts.stdio = parse_spawn_stdio(ctx, *o.stdio, opts.stdio, "spawn-isolated-opts");
  const value_t *child_args = o.args;
  std::string call;
  if (src.fn) {
    call = function_call(ctx, args.context(), *src.fn, child_args, /*isolated=*/true,
                         "spawn-isolated-opts");
    child_args = nullptr; // in the call
  }
  return spawn_isolated_with(ctx, args.context(), src.text, std::move(call), std::move(opts),
                             clamped, child_args);
}

value_t intrinsic_fork(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 0, "fork");
  require_sched(ctx, "fork");
  // The running process forks (td B28): its context's pid only when no step runs (a host's
  // context, as pycvc's and Ariadne's, has a placeholder pid).
  int pid = ctx->sched->current_pid();
  const bool stepping = pid >= 0;
  if (!stepping)
    pid = ctx->pid;
  // Inside with-lock the child would run in sections it doesn't hold (design 5.11). The mirror is
  // read directly: asking for the home would make one for a scheduler that never locked.
  if (const process_ptr &p = ctx->sched->current_process(); p && detail::lock_home::holds_locks(*p))
    throw dsl_error("LockError", "fork: not inside with-lock", "dsl",
                    {{"reason", value_t(std::string("fork"))}});
  // Inside a data job's step (a native's job calling fork on the native stack, as a host's script
  // slice can, or a generator's body): the running process's top frame waits on that job, which
  // a child could not finish, so the child would finish the call with 0 and run the rest of the
  // program a second time. The schedulers refuse it too (fork returns -1); this says why.
  if (const exec_context *cx = args.context(); stepping && cx && cx->data_jobs > 0)
    throw dsl_error("RuntimeError", "fork: not inside a native function's data job", "dsl",
                    {{"reason", value_t(std::string("data-job"))}});
  int child = ctx->sched->fork(pid);
  if (child >= 0 && ctx->on_child)
    ctx->on_child(child);
  return value_t(static_cast<int64_t>(child));
}

value_t intrinsic_self_pid(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "self-pid");
  int pid = (ctx->sched && ctx->sched->current_pid() >= 0) ? ctx->sched->current_pid() : ctx->pid;
  return value_t(static_cast<int64_t>(pid));
}

value_t intrinsic_self_uid(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "self-uid");
  return value_t(ctx->uid);
}

namespace {
// Whose a control intrinsic's call is (S2-Q8, exec_router.h's owner rule): the stepping process's
// owner, else the context's own process's, else "" (a host's context): "" sees and controls every
// process of its scheduler, as before, and nothing in another group.
std::string acting_owner(const intrinsics_context *ctx) {
  const process *p = running_process(ctx);
  return p ? p->owner : std::string();
}
} // namespace

// kill, pause and resume under the owner rule (scheduler_base::control_as): another owner's pid is
// unknown; a pid in another group of the caller's owner is posted there, #t for "requested".
value_t intrinsic_kill(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "kill");
  require_sched(ctx, "kill");
  int pid = static_cast<int>(as_int(args[0], "kill"));
  return value_t(ctx->sched->control_as(acting_owner(ctx), pid, control_cmd::kind::kill));
}

value_t intrinsic_pause(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "pause");
  require_sched(ctx, "pause");
  int pid = static_cast<int>(as_int(args[0], "pause"));
  return value_t(ctx->sched->control_as(acting_owner(ctx), pid, control_cmd::kind::pause));
}

value_t intrinsic_resume(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "resume");
  require_sched(ctx, "resume");
  int pid = static_cast<int>(as_int(args[0], "resume"));
  return value_t(ctx->sched->control_as(acting_owner(ctx), pid, control_cmd::kind::resume));
}

value_t intrinsic_sleep(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "sleep");
  require_sched(ctx, "sleep");
  double seconds = as_number(args[0], "sleep");
  if (seconds < 0)
    throw std::runtime_error("sleep: duration must be non-negative");
  int pid = ctx->sched->current_pid();
  if (pid < 0)
    pid = ctx->pid;
  return value_t(ctx->sched->sleep(pid, seconds));
}

// Park the process `pid` (stepping now) at the native call being applied in `ectx`, waiting on
// `channel`, for `timeout` seconds at most (docs/STATE_EXEC_EXCEPTIONS.md 3.9).
void park_await(intrinsics_context *ctx, exec_context *ectx, int pid, const std::string &channel,
                std::optional<double> timeout, detail::await_request request) {
  const bool parked = timeout ? ctx->sched->receive_message_until(pid, channel, *timeout)
                              : ctx->sched->receive_message(pid, channel);
  if (!parked)
    throw std::runtime_error("cannot suspend process " + std::to_string(pid));
  request_await(ectx, std::move(request));
}

// S1-Q2 (td 4.9): a threaded future is finished by the scheduler its completion is posted to, so
// awaiting it from another one raises, before anything reads, parks on or waits for the call. An
// inline future (no owner) was settled before it returned: a plain value any scheduler may read.
// Owners are compared by serial, not address: a host can keep a future after its scheduler is
// gone, and a later scheduler can sit at the freed address (R1-mid C-m13). A movable process's
// sched is its forwarder, whose serial is its own: the group's scheduler holding it now is
// resolved()'s (S3-Q5).
void check_future_owner(const intrinsics_context *ctx, const detail::awaitable &call) {
  const std::uint64_t owner = call.owner_serial();
  if (owner != 0 && owner != ctx->sched->resolved().serial())
    throw dsl_error("RuntimeError", kForeignFutureError, "async");
}

// (await f [seconds]): an async call's future returns its value or raises its exception once it
// finishes (at once if it has); a channel future, the value its producer delivers; anything
// else, itself, after a frame. With seconds, a future that hasn't finished by then raises
// TimeoutError; the work goes on, and the future can be awaited again.
value_t intrinsic_await(intrinsics_context *ctx, call_args args) {
  if (args.empty() || args.size() > 2)
    throw dsl_error("TypeError",
                    "await: expected 1 or 2 arguments, got " + std::to_string(args.size()));
  require_sched(ctx, "await");
  std::optional<double> timeout;
  if (args.size() == 2) {
    timeout = as_number(args[1], "await");
    if (*timeout < 0)
      throw dsl_error("ValueError", "await: the timeout must be non-negative");
  }
  int pid = ctx->sched->current_pid();
  // Only a process a scheduler is stepping can park at the call; a unit-test context with no
  // step running falls back to its own pid and the placeholder park.
  const bool stepping = pid >= 0;
  if (pid < 0)
    pid = ctx->pid;
  process *proc = nullptr;
  if (ctx->sched->current_process())
    proc = ctx->sched->current_process().get();
  else if (ctx->proc)
    proc = ctx->proc.get();

  if (is_async_future(args[0])) {
    const std::shared_ptr<detail::awaitable> call = async_call_of_future(args[0]);
    if (!call)
      throw dsl_error("RuntimeError",
                      "await: the call can't resume (its future was restored from a snapshot)",
                      "async");
    check_future_owner(ctx, *call); // msg-recv on a future comes here too
    if (call->finished())
      return call->outcome();
    const std::string channel = *future_channel_of(args[0]);
    if (stepping && can_await(args.context())) {
      park_await(ctx, args.context(), pid, channel, timeout,
                 {channel, call->function_name(), detail::make_awaitable_handle(call)});
      return nil_value();
    }
    // Nowhere to park (a generator's body, a native call's call): wait here, blocking the step.
    if (!call->wait(timeout))
      throw dsl_error("TimeoutError",
                      call->function_name() + ": no result within the time it was given", "async",
                      {{"function", value_t(call->function_name())}});
    return call->outcome();
  }

  // A channel future {"__future__": chan} → a value-carrying park (the §13.8 proper await):
  // suspend until the producer delivers, then resume with the resolved value threaded into the
  // enclosing expression.
  if (const std::optional<std::string> fchan = future_channel_of(args[0])) {
    enforce_sandbox_channel(ctx, *fchan, /*resolved=*/true, "await");
    if (stepping && can_await(args.context())) {
      if (proc && !proc->inbox.empty()) {
        value_t msg = std::move(proc->inbox.front());
        proc->inbox.pop();
        return msg;
      }
      if (std::optional<value_t> pending = ctx->sched->pop_pending_message(*fchan))
        return std::move(*pending);
      park_await(ctx, args.context(), pid, *fchan, timeout, {*fchan, "await", nil_value()});
      return nil_value();
    }
    if (timeout)
      throw dsl_error("RuntimeError", "await: can't wait with a timeout here");
    return park_on_channel(ctx->sched, proc, pid, *fchan);
  }
  // An already-settled value → the cooperative one-frame yield await has always been (a no-op on a
  // scheduler with no frames, where await is identity), then resume with the value unchanged.
  ctx->sched->yield_frame(pid);
  return args[0];
}

// (await-all (list f1 f2 ...)): wait for every future in the list (an async call's, or a
// channel's), then return their values in order, or raise the first failure in list order once
// all have finished (docs/STATE_EXEC_EXCEPTIONS.md 3.3). Anything else in the list is its own
// value. It waits for one future at a time: each channel future's message takes its place in the
// call's list (await_request::slot) and the call is applied again.
value_t intrinsic_await_all(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 1, "await-all");
  require_sched(ctx, "await-all");
  const list_ptr *lp = std::get_if<list_ptr>(&args[0].v);
  if (!lp || !*lp)
    throw dsl_error("TypeError",
                    "await-all: expected a list of futures, got " + args[0].type_name());
  const std::vector<value_t> &items = **lp;
  // Every future's owner first (S1-Q2): a list holding another scheduler's future raises before
  // the call waits for, or parks on, any entry.
  for (const value_t &f : items)
    if (is_async_future(f))
      if (const std::shared_ptr<detail::awaitable> call = async_call_of_future(f))
        check_future_owner(ctx, *call);
  const int pid = ctx->sched->current_pid();
  const bool parkable = pid >= 0 && can_await(args.context());
  for (std::size_t i = 0; i < items.size(); ++i) {
    const value_t &f = items[i];
    if (detail::awaited_of(f))
      continue; // a channel future's message, delivered
    if (!is_async_future(f)) {
      const std::optional<std::string> chan = future_channel_of(f);
      if (!chan)
        continue;
      enforce_sandbox_channel(ctx, *chan, /*resolved=*/true, "await-all");
      if (!parkable)
        throw dsl_error("RuntimeError", "await-all: can't wait for a channel future here");
      detail::await_request r{*chan, "await-all", nil_value(), /*retry=*/true, i};
      if (std::optional<value_t> pending = ctx->sched->pop_pending_message(*chan)) {
        r.ready = std::move(*pending);
        request_await(args.context(), std::move(r));
      } else {
        park_await(ctx, args.context(), pid, *chan, std::nullopt, std::move(r));
      }
      return nil_value();
    }
    const std::shared_ptr<detail::awaitable> call = async_call_of_future(f);
    if (!call)
      throw dsl_error("RuntimeError",
                      "await-all: a call can't resume (its future was restored from a snapshot)",
                      "async");
    if (call->finished())
      continue;
    // The first one still running: wait for it, then look at the list again.
    if (parkable) {
      const std::string channel = *future_channel_of(f);
      park_await(ctx, args.context(), pid, channel, std::nullopt,
                 {channel, "await-all", detail::make_awaitable_handle(call), /*retry=*/true});
      return nil_value();
    }
    call->wait(std::nullopt);
  }
  std::vector<value_t> values;
  values.reserve(items.size());
  for (const value_t &f : items) { // outcome() raises the first failure in list order
    if (const value_t *msg = detail::awaited_of(f))
      values.push_back(*msg);
    else
      values.push_back(is_async_future(f) ? async_call_of_future(f)->outcome() : f);
  }
  return make_list(std::move(values));
}

value_t intrinsic_ps(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "ps");
  require_sched(ctx, "ps");
  auto procs = ctx->sched->list_processes();
  // The owner rule (S2-Q8): an owned caller lists only its owner's processes.
  const std::string owner = acting_owner(ctx);
  std::vector<value_t> result;
  result.reserve(procs.size());
  // One row's dict: the same keys for a local row and another group's.
  const auto row = [](int pid, const std::string &name, process_status status, int priority,
                      const std::string &uid, std::uint64_t steps, const std::string &scope,
                      const std::string &row_owner) {
    std::vector<std::pair<std::string, value_t>> entries;
    entries.emplace_back("pid", value_t(static_cast<int64_t>(pid)));
    entries.emplace_back("name", value_t(name));
    entries.emplace_back("status", value_t(std::string(to_string(status))));
    entries.emplace_back("priority", value_t(static_cast<int64_t>(priority)));
    entries.emplace_back("uid", value_t(uid));
    entries.emplace_back("steps", value_t(static_cast<int64_t>(steps)));
    // Whose it is: its chroot relative to its owner's root (docs/roadmap/ARIADNE_SHELL.md 4.10).
    entries.emplace_back("scope", value_t(scope));
    // Its owner tag ("ari#<n>:<prefix>" for an Ariadne document's; "" unowned; SDK-9).
    entries.emplace_back("owner", value_t(row_owner));
    return make_dict(std::move(entries));
  };
  std::vector<int> listed;
  for (auto &pi : procs) {
    if (!owner.empty() && pi.owner != owner)
      continue;
    result.push_back(
        row(pi.pid, pi.name, pi.status, pi.priority, pi.uid, pi.step_count, pi.scope, pi.owner));
    listed.push_back(pi.pid);
  }
  // S2c (S2-Q8): an owned caller's processes in other groups, and those moving into this one, as
  // each last published them, after the local rows, in pid order (exec_router::owner_rows: one row
  // per pid, mid-move too; a pid listed here is not repeated). An unowned caller's ps stays local
  // (S2-Q7).
  exec_router *const router = owner.empty() ? nullptr : ctx->sched->app_router();
  if (!router)
    return make_list(std::move(result));
  std::sort(listed.begin(), listed.end());
  const auto *here = dynamic_cast<const async_scheduler *>(&ctx->sched->resolved());
  std::vector<published_process> merged = router->owner_rows(owner, here);
  if (here && here->route_self()) {
    // A process moving into this group: the directory places it here, this table has no row of it
    // yet, and this group's arriving row has it (published_rows: pub_mu_ alone, then the
    // directory's shard mutex alone; nothing posted). Read after owner_rows: a move whose source
    // republished before owner_rows read it wrote this row first. A pid both list (the directory
    // turned to here between the two reads) is listed once.
    for (published_process &r : here->published_rows()) {
      if (r.owner != owner || std::binary_search(listed.begin(), listed.end(), r.pid))
        continue;
      const std::optional<directory_entry> e = router->directory().find(r.pid);
      if (e && e->group == here->route_self())
        merged.push_back(std::move(r));
    }
    std::stable_sort(
        merged.begin(), merged.end(),
        [](const published_process &x, const published_process &y) { return x.pid < y.pid; });
    merged.erase(std::unique(merged.begin(), merged.end(),
                             [](const published_process &x, const published_process &y) {
                               return x.pid == y.pid;
                             }),
                 merged.end());
  }
  for (const published_process &r : merged)
    if (!std::binary_search(listed.begin(), listed.end(), r.pid))
      result.push_back(
          row(r.pid, r.name, r.status, r.base_priority, r.uid, r.steps, r.scope, r.owner));
  return make_list(std::move(result));
}

// The budget-by-kind fields of `info`, as dict entries.
static void append_budget_usage(std::vector<std::pair<std::string, value_t>> &entries,
                                const process_info &info) {
  entries.emplace_back("read_steps", value_t(static_cast<int64_t>(info.read_steps)));
  entries.emplace_back("eval_steps", value_t(static_cast<int64_t>(info.eval_steps)));
  entries.emplace_back("data_steps", value_t(static_cast<int64_t>(info.data_steps)));
  entries.emplace_back("data_nodes", value_t(static_cast<int64_t>(info.data_nodes)));
  entries.emplace_back("read_time", value_t(info.read_time));
  entries.emplace_back("eval_time", value_t(info.eval_time));
  entries.emplace_back("data_time", value_t(info.data_time));
  // What its async calls were charged (docs/STATE_EXEC_EXCEPTIONS.md 3.8).
  entries.emplace_back("async_calls", value_t(static_cast<int64_t>(info.async_calls)));
  entries.emplace_back("async_steps", value_t(static_cast<int64_t>(info.async_steps)));
  entries.emplace_back("async_time", value_t(info.async_time));
  entries.emplace_back("async_cpu_time", value_t(info.async_cpu_time));
}

namespace {
// A waiting_on text as the program reads it: a lock key as it would write it (gap G-17).
std::string shown_waiting_on(const intrinsics_context *ctx, std::string on) {
  const std::string_view lock_prefix = "lock /";
  if (on.rfind(lock_prefix, 0) == 0)
    on = "lock " + detail::lock_home::show(on.substr(lock_prefix.size()), ctx->root_path);
  return on;
}

// inspect of a pid the caller's scheduler lacks (S3-Q4, SI-3): for an owned caller, a process of
// its owner in another group as that group last published it (exec_router::info; a spawn-isolated
// child placed in a spawn group), else an ended child of its owner's spawn set (the set's ring,
// status only); with the fields a published row has. Nil otherwise, and for an unowned caller, as
// before.
value_t inspect_elsewhere(const intrinsics_context *ctx, int pid) {
  const std::string owner = acting_owner(ctx);
  exec_router *const router = owner.empty() ? nullptr : ctx->sched->app_router();
  if (!router)
    return nil_value();
  std::optional<published_process> row = router->info(pid);
  if (!row || row->owner != owner) {
    row.reset();
    if (const std::shared_ptr<detail::spawn_targets> set = router->spawn_targets_of(owner))
      row = set->ended(pid);
    if (!row || row->owner != owner)
      return nil_value();
  }
  std::vector<std::pair<std::string, value_t>> entries;
  entries.emplace_back("pid", value_t(static_cast<int64_t>(row->pid)));
  entries.emplace_back("name", value_t(row->name));
  entries.emplace_back("status", value_t(std::string(to_string(row->status))));
  entries.emplace_back("priority", value_t(static_cast<int64_t>(row->base_priority)));
  entries.emplace_back("uid", value_t(row->uid));
  entries.emplace_back("scope", value_t(row->scope));
  entries.emplace_back("owner", value_t(row->owner));
  entries.emplace_back("steps", value_t(static_cast<int64_t>(row->steps)));
  // S2c: local inspect's names for the row's counters (S2-Q9: they may lag up to 100 ms).
  entries.emplace_back("elapsed_time", value_t(row->run_seconds));
  entries.emplace_back("memory", value_t(static_cast<int64_t>(row->memory)));
  entries.emplace_back("parent_pid", value_t(static_cast<int64_t>(row->parent_pid)));
  entries.emplace_back("locks_held", value_t(static_cast<int64_t>(row->locks_held.size())));
  entries.emplace_back("effective_priority",
                       value_t(static_cast<int64_t>(row->effective_priority)));
  entries.emplace_back("priority_floor", value_t(static_cast<int64_t>(row->floor)));
  if (!row->waits_on.empty())
    entries.emplace_back("waiting_on", value_t(shown_waiting_on(ctx, std::move(row->waits_on))));
  return make_dict(std::move(entries));
}
} // namespace

value_t intrinsic_inspect(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "inspect");
  require_sched(ctx, "inspect");
  int pid = static_cast<int>(as_int(args[0], "inspect"));
  auto info = ctx->sched->get_process_info(pid);
  if (!info)
    return inspect_elsewhere(ctx, pid);
  // The owner rule (S2-Q8): another owner's process is unknown to an owned caller.
  if (const std::string owner = acting_owner(ctx); !owner.empty() && info->owner != owner)
    return nil_value();
  std::vector<std::pair<std::string, value_t>> entries;
  entries.emplace_back("pid", value_t(static_cast<int64_t>(info->pid)));
  entries.emplace_back("name", value_t(info->name));
  entries.emplace_back("status", value_t(std::string(to_string(info->status))));
  entries.emplace_back("priority", value_t(static_cast<int64_t>(info->priority)));
  entries.emplace_back("uid", value_t(info->uid));
  entries.emplace_back("gid", value_t(info->gid));
  entries.emplace_back("scope", value_t(info->scope));
  entries.emplace_back("owner", value_t(info->owner));
  entries.emplace_back("steps", value_t(static_cast<int64_t>(info->step_count)));
  append_budget_usage(entries, *info);
  entries.emplace_back("elapsed_time", value_t(info->elapsed_time));
  entries.emplace_back("memory", value_t(static_cast<int64_t>(info->current_memory)));
  entries.emplace_back("heap_memory", value_t(static_cast<int64_t>(info->heap_memory)));
  entries.emplace_back("peak_memory", value_t(static_cast<int64_t>(info->peak_memory)));
  entries.emplace_back("max_memory", value_t(static_cast<int64_t>(info->max_memory)));
  entries.emplace_back("max_time", value_t(info->max_time));
  entries.emplace_back("messages", value_t(static_cast<int64_t>(info->message_count)));
  entries.emplace_back("max_messages", value_t(static_cast<int64_t>(info->max_messages)));
  entries.emplace_back("message_bytes", value_t(static_cast<int64_t>(info->message_bytes)));
  entries.emplace_back("max_message_bytes", value_t(static_cast<int64_t>(info->max_message_bytes)));
  entries.emplace_back("parent_pid", value_t(static_cast<int64_t>(info->parent_pid)));
  if (info->exit_error)
    entries.emplace_back("exit_error", value_t(*info->exit_error));
  if (info->exit_exception)
    entries.emplace_back("exception", *info->exit_exception);
  entries.emplace_back("locks_held", value_t(static_cast<int64_t>(info->locks_held)));
  // The priority it is picked by, a boost included, and its floor (design 7.1, 6.2): `priority`
  // above stays the base.
  entries.emplace_back("effective_priority",
                       value_t(static_cast<int64_t>(info->effective_priority)));
  entries.emplace_back("priority_floor", value_t(static_cast<int64_t>(info->priority_floor)));
  if (info->waiting_on)
    entries.emplace_back("waiting_on", value_t(shown_waiting_on(ctx, *info->waiting_on)));
  return make_dict(std::move(entries));
}

// ---------------------------------------------------------------------------
// Resource intrinsics
// ---------------------------------------------------------------------------

value_t intrinsic_memory_usage(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "memory-usage");
  if (!ctx->tracker)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(ctx->tracker->current_bytes(ctx->pid)));
}

value_t intrinsic_memory_limit(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "memory-limit");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(p->max_memory));
}

value_t intrinsic_time_elapsed(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "time-elapsed");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(0.0);
  return value_t(p->elapsed_time());
}

// (time-now): the wall clock, seconds since the Unix epoch (UTC) with a fraction, for "2h ago"
// against a stored timestamp. Not the program's budget clock: that is (time-elapsed).
value_t intrinsic_time_now(intrinsics_context *, std::span<const value_t> args) {
  expect_exact(args, 0, "time-now");
  return value_t(
      std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count());
}

value_t intrinsic_time_limit(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "time-limit");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(0.0);
  return value_t(static_cast<double>(p->max_time));
}

value_t intrinsic_message_count(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "message-count");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(p->message_count));
}

value_t intrinsic_message_limit(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "message-limit");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(p->max_messages));
}

value_t intrinsic_message_bytes(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "message-bytes");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(p->message_bytes));
}

value_t intrinsic_message_bytes_limit(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "message-bytes-limit");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(p->max_message_bytes));
}

// What the current process's budget went on: steps, seconds and deep-data nodes by kind (read,
// eval, data), what its async calls were charged, plus the total steps -- the same fields
// inspect reports for any pid.
value_t intrinsic_budget_usage(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "budget-usage");
  // The running process, as self-pid finds it: the scheduler's current one, else the context's.
  process_info info{};
  if (ctx->sched && ctx->sched->current_pid() >= 0) {
    if (auto running = ctx->sched->get_process_info(ctx->sched->current_pid()))
      info = *running;
  } else if (ctx->proc) {
    info.step_count = ctx->proc->step_count();
    fill_budget_usage(info, ctx->proc->state.stats);
    fill_async_usage(info, *ctx->proc);
  }
  std::vector<std::pair<std::string, value_t>> entries;
  entries.emplace_back("steps", value_t(static_cast<int64_t>(info.step_count)));
  append_budget_usage(entries, info);
  return make_dict(std::move(entries));
}

value_t intrinsic_step_count(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "step-count");
  const process *p = running_process(ctx);
  if (!p)
    return value_t(int64_t(0));
  return value_t(static_cast<int64_t>(p->step_count()));
}

// ---------------------------------------------------------------------------
// System identity intrinsics
// ---------------------------------------------------------------------------

value_t intrinsic_cluster_id(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "cluster-id");
  return value_t(ctx->cluster_id);
}

value_t intrinsic_node_id(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "node-id");
  return value_t(ctx->node_id);
}

value_t intrinsic_scheduler_stats(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "scheduler-stats");
  require_sched(ctx, "scheduler-stats");
  auto s = ctx->sched->get_stats();
  std::vector<std::pair<std::string, value_t>> entries;
  entries.emplace_back("total", value_t(static_cast<int64_t>(s.total_processes)));
  entries.emplace_back("running", value_t(static_cast<int64_t>(s.running)));
  entries.emplace_back("ready", value_t(static_cast<int64_t>(s.ready)));
  entries.emplace_back("paused", value_t(static_cast<int64_t>(s.paused)));
  entries.emplace_back("terminated", value_t(static_cast<int64_t>(s.terminated)));
  entries.emplace_back("killed", value_t(static_cast<int64_t>(s.killed)));
  entries.emplace_back("failed", value_t(static_cast<int64_t>(s.failed)));
  entries.emplace_back("steps", value_t(static_cast<int64_t>(s.total_steps)));
  return make_dict(std::move(entries));
}

// ---------------------------------------------------------------------------
// Expiry intrinsics
// ---------------------------------------------------------------------------

value_t intrinsic_state_expire(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 2, "state-expire");
  require_root(ctx, "state-expire");
  auto &path = as_string(args[0], "state-expire");
  double secs = as_number(args[1], "state-expire");
  const state_ptr node = find_node(ctx, path);
  if (!node)
    throw std::runtime_error("state-expire: path not found: " + path);
  node->expireAfter(boost::posix_time::milliseconds(static_cast<int64_t>(secs * 1000.0)));
  return nil_value();
}

value_t intrinsic_state_expire_at(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 2, "state-expire-at");
  require_root(ctx, "state-expire-at");
  auto &path = as_string(args[0], "state-expire-at");
  auto &iso = as_string(args[1], "state-expire-at");
  const state_ptr node = find_node(ctx, path);
  if (!node)
    throw std::runtime_error("state-expire-at: path not found: " + path);
  auto pt = boost::posix_time::time_from_string(iso);
  node->expireAt(pt);
  return nil_value();
}

value_t intrinsic_state_has_expiry(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-has-expiry");
  require_root(ctx, "state-has-expiry");
  auto &path = as_string(args[0], "state-has-expiry");
  const state_ptr node = find_node(ctx, path);
  if (!node)
    return false_value();
  return value_t(node->hasExpiry());
}

value_t intrinsic_state_is_expired(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-is-expired");
  require_root(ctx, "state-is-expired");
  auto &path = as_string(args[0], "state-is-expired");
  const state_ptr node = find_node(ctx, path);
  if (!node)
    return false_value();
  return value_t(node->isExpired());
}

value_t intrinsic_state_clear_expiry(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "state-clear-expiry");
  require_root(ctx, "state-clear-expiry");
  auto &path = as_string(args[0], "state-clear-expiry");
  const state_ptr node = find_node(ctx, path);
  if (!node)
    throw std::runtime_error("state-clear-expiry: path not found: " + path);
  node->clearExpiry();
  return nil_value();
}

value_t intrinsic_state_sweep(intrinsics_context *ctx, std::span<const value_t> args) {
  if (args.size() > 1)
    throw std::runtime_error("state-sweep-expired: expected 0-1 argument(s), got " +
                             std::to_string(args.size()));
  require_root(ctx, "state-sweep-expired");
  cvc::state *target = &pinned_root(ctx);
  chain_pins pins(ctx->pin_scratch); // the sweep emits up the target's chain
  state_ptr held;
  if (args.size() == 1) {
    auto &path = as_string(args[0], "state-sweep-expired");
    held = find_node(ctx, path, pins.get());
    if (!held)
      return value_t(int64_t(0));
    target = held.get();
  }
  return value_t(static_cast<int64_t>(target->sweepExpired()));
}

// ---------------------------------------------------------------------------
// Messaging intrinsics
// ---------------------------------------------------------------------------

// §12 channel scoping: resolve a message channel to its scheduler key, mirroring how state paths
// are chrooted. resolve_channel_key (intrinsics.h) does the pure-string rules ('#'-runtime +
// empty-root identity, '/'-global escape, else "<root_path>.channels.<name>"); this adds grant-link
// following — a §12 mount plants a transparent link at <root_path>.channels.<name> (wire_holes), so
// a sender and a granted receiver resolve to ONE absolute key via the SAME resolveLink() state uses
// (no parallel registry, no async_scheduler change). Every msg-* intrinsic resolves once at entry.
// `granted_read_only`, when given, says whether the key came through a grant the mount made
// read-only (`mode: ro`, the map form's default, so the link is not writable): the document may
// receive on such a channel, never send on it (msg-send refuses).
std::string resolve_channel(intrinsics_context *ctx, const std::string &channel,
                            bool *granted_read_only = nullptr) {
  if (granted_read_only)
    *granted_read_only = false;
  const std::string key = resolve_channel_key(ctx ? ctx->root_path : std::string(), channel);
  // IO-1: `<key>#send` is where a sender parked on a full channel waits (channel_flow.h): the
  // scheduler's own, so no program may send, receive, count or close on it.
  if (detail::is_send_wait_key(key))
    throw dsl_error("ValueError", "msg-*: '" + channel +
                                      "' is the key a sender parked on a full channel waits on "
                                      "(it ends in #send), which only the scheduler uses");
  // Only a private-by-prefix channel (not a '#'-runtime channel, not a '/'-global, non-empty root)
  // can carry a planted grant link; if one is planted, follow it to the granted target's key.
  if (ctx && ctx->root && !ctx->root_path.empty() && channel.find('#') == std::string::npos &&
      !(!channel.empty() && channel.front() == '/')) {
    const std::string rel = std::string("channels") + cvc::state::SEPARATOR + channel;
    if (const state_ptr n = find_node(ctx, rel)) {
      // A grant is a transparent link whose TARGET PATH is the shared channel key. Read the target
      // string directly (linkTarget), NOT resolveLink: a channel is a scheduler key, not a state
      // value, so the target node need not exist (resolveLink would report it "broken"). The stored
      // target is app-root-relative, exactly what the sender's own resolve produces — so a granted
      // receiver and the sender agree on one key. Single hop (the §12 mount-grant model).
      if (n->isLink() && n->linkMode() == cvc::state::link_mode::transparent) {
        const std::string tgt = n->linkTarget();
        if (!tgt.empty()) {
          if (granted_read_only)
            *granted_read_only = !n->linkWritable(); // wire_holes: setLinkWritable(rw)
          return tgt; // granted: resolve to the parent/shared channel key
        }
      }
    }
  }
  return key;
}

// §12 channel enforcement (runtime backstop). When the host installed a strict channel_policy on
// this context, a msg-* on an undeclared channel is refused — the completeness layer for DYNAMIC
// channel names the load-time lint can't see. Allowed: a '#'-runtime channel; a declared channel; a
// declared app-root-global (for a '/'-ref); or a channel granted via a planted transparent-link
// (a §12 mount grant). Otherwise throw (the action lane catches it fail-safe and warns once). A
// no-op unless enforce is set (warn/off leave it false — the load lint handled those at load).
void enforce_channel_policy(intrinsics_context *ctx, const std::string &channel, const char *verb) {
  enforce_sandbox_channel(ctx, channel, /*resolved=*/false, verb);
  if (!ctx || !ctx->channels || !ctx->channels->enforce)
    return;
  if (channel.find('#') != std::string::npos)
    return; // runtime-internal channel (tick/key/pointer) — never enforced
  if (is_stdio_name(channel))
    return; // IO-2: stdin, stdout and stderr are reserved, bound or not (ARIADNE.md §8)
  const channel_policy &p = *ctx->channels;
  if (!channel.empty() && channel.front() == '/') {
    const std::string g = channel.substr(1);
    if (std::find(p.global.begin(), p.global.end(), g) != p.global.end())
      return; // a declared app-root-global
    throw std::runtime_error("channel policy: undeclared app-root-global '/" + g +
                             "' (declare it as a global in the channels: block)");
  }
  if (std::find(p.declared.begin(), p.declared.end(), channel) != p.declared.end())
    return;        // a declared channel
  if (ctx->root) { // or a channel granted via a planted transparent-link (a §12 mount grant)
    const std::string rel = std::string("channels") + cvc::state::SEPARATOR + channel;
    if (const state_ptr n = find_node(ctx, rel))
      if (n->isLink() && n->linkMode() == cvc::state::link_mode::transparent &&
          !n->linkTarget().empty())
        return;
  }
  throw std::runtime_error("channel policy: undeclared channel '" + channel +
                           "' (add it to the channels: block, or relax lint.channels)");
}

// What msg-send can't carry in `v`, after encode_cbor refused it: the type of its first closure,
// native function, generator or host object, with " (nested in a list)" or " (nested in a dict)"
// below the top; or empty when the refusal was the nesting itself, past kMaxCborDepth (a list that
// holds itself is one). The walk keeps encode_cbor's order, so it names what that met first, and it
// stops at the depth encode_cbor stops at.
std::optional<std::string> unsendable_part(const value_t &v, const char *in, int depth) {
  if (depth > kMaxCborDepth)
    return std::string();
  if (const list_ptr *l = std::get_if<list_ptr>(&v.v)) {
    if (*l)
      for (const value_t &e : **l)
        if (std::optional<std::string> why = unsendable_part(e, "list", depth + 1))
          return why;
    return std::nullopt;
  }
  if (const dict_ptr *d = std::get_if<dict_ptr>(&v.v)) {
    if (*d)
      for (const auto &kv : **d)
        if (std::optional<std::string> why = unsendable_part(kv.second, "dict", depth + 1))
          return why;
    return std::nullopt;
  }
  if (std::holds_alternative<closure_ptr>(v.v) || std::holds_alternative<native_fn>(v.v) ||
      std::holds_alternative<generator_ptr>(v.v) || std::holds_alternative<data_object_ptr>(v.v))
    return v.type_name() + (in ? std::string(" (nested in a ") + in + ")" : std::string());
  return std::nullopt;
}

// Whether a media type names CBOR: application/cbor, or any type with the +cbor suffix (RFC 6839).
// Case is ignored, and so are parameters after a ';'.
bool is_cbor_media_type(std::string_view type) {
  type = type.substr(0, type.find(';'));
  while (!type.empty() && (type.back() == ' ' || type.back() == '\t'))
    type.remove_suffix(1);
  std::string t(type);
  std::transform(t.begin(), t.end(), t.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return t == "application/cbor" || (t.size() > 5 && t.ends_with("+cbor"));
}

// IO-1 (channel_flow.h): declare `key` to the scheduler when the context's document gave it a
// capacity or a full policy (channel_policy::flow), before a send, a close or the stats read it.
// A document that declares none costs one empty() check. IO-1b: its copies' own policies go
// first, so a `wait` copy no program has named yet paces the first send. The copies were checked
// once, in the declaring document's scope, when it loaded (Runtime::set_channel_flow): a program
// that sends here, a sandboxed one through a grant included, gets them, and its send is never
// refused for one.
void declare_flow(intrinsics_context *ctx, const std::string &key) {
  if (!ctx->channels || ctx->channels->flow.empty())
    return;
  const auto &flow = ctx->channels->flow;
  for (const auto &[k, policy] : flow)
    if (k == key) {
      for (const std::string &c : policy.copies) {
        for (const auto &[ck, cp] : flow)
          if (ck == c) {
            ctx->sched->declare_channel(c, cp);
            break;
          }
      }
      ctx->sched->declare_channel(key, policy);
      return;
    }
}

// {status "error" path reason <why>}: a send a channel refused (IO-1: closed or full), or the
// key's home did (ingress full). `path` is the channel as the program named it.
value_t refused_send(const std::string &path, const char *why) {
  return make_dict({{"status", value_t(std::string("error"))},
                    {"path", value_t(path)},
                    {"reason", value_t(std::string(why))}});
}

// What a msg-send sends, made and checked before anything is sent or counted: on a channel, and
// through a bound stdout or stderr (IO-2), the same rule. A string is text, bytes are bytes, and
// any other value that is data (nil, bool, int, float, symbol, list, dict, and strings and bytes
// inside them) is its CBOR (value_cbor.h, symbols as themselves), labelled application/cbor.
struct sent_payload {
  const value_t &value;     // the call's argument
  std::string cbor;         // its CBOR; empty for a string or bytes
  std::string content_type; // the call's, or the default for its type
  // What a receiver gets as the envelope's payload: the value sent, with its type. A list or dict
  // is the one its CBOR decodes to, not the sender's: a receiver gets what a receiver across the
  // state bus would, shares nothing with the sender, and may run on another group's thread (a key
  // homed elsewhere is posted there as it is).
  value_t received;

  bool text() const { return std::holds_alternative<std::string>(value.v); }
  // What the state bus carries, a byte capacity counts and max_message_bytes adds.
  const std::string &bytes() const {
    if (const auto *s = std::get_if<std::string>(&value.v))
      return *s;
    if (const auto *b = std::get_if<bytes_value>(&value.v))
      return b->data;
    return cbor;
  }
};

// (msg-send channel payload [content-type])'s payload. A closure, native function, generator or
// host object is not data: a TypeError. A list or dict nested too deep, and a content type that
// doesn't say CBOR for a value sent as CBOR, are a ValueError.
sent_payload payload_to_send(call_args args) {
  sent_payload p{args[1], {}, {}, args[1]};
  const bool raw = std::holds_alternative<bytes_value>(p.value.v);
  const bool typed = !p.text() && !raw;
  if (typed) {
    const cbor_options opts{/*handles=*/nullptr, /*symbols=*/true};
    try {
      p.cbor = encode_cbor(p.value, opts);
      // Now, not once it is sent: the decoder refuses a symbol at the depth the encoder allows.
      if (std::holds_alternative<list_ptr>(p.value.v) ||
          std::holds_alternative<dict_ptr>(p.value.v))
        p.received = decode_cbor(p.cbor, opts);
    } catch (const std::invalid_argument &e) {
      const std::optional<std::string> part = unsendable_part(p.value, nullptr, 0);
      if (part && !part->empty())
        throw dsl_error("TypeError", "msg-send: a " + *part +
                                         " can't be sent: a message is data (nil, bool, int, "
                                         "float, string, bytes, symbol, list or dict)");
      throw dsl_error("ValueError", std::string("msg-send: ") + e.what());
    }
  }
  p.content_type = p.text() ? "text/plain" : raw ? "application/octet-stream" : "application/cbor";
  if (args.size() > 2) {
    p.content_type = as_string(args[2], "msg-send");
    if (typed && !is_cbor_media_type(p.content_type))
      throw dsl_error("ValueError", "msg-send: a " + p.value.type_name() +
                                        " is sent as CBOR, so its content type is "
                                        "application/cbor or ends in +cbor, not '" +
                                        p.content_type + "'");
  }
  return p;
}

// Why a send of `bytes` on `key` (`path` as the program named it) waits. IO-1b's default 12:
// for a channel with tee: copies, which one is full, by its key, or the senders parked before it;
// any other channel is full itself (IO-1's D6b text).
std::string why_send_waits(const scheduler_base &sched, const std::string &key,
                           const std::string &path, std::size_t bytes) {
  const std::string full = "the channel '" + path + "' is full and waits for room (full: wait)";
  const channel_stats ps = sched.get_channel_stats(key);
  if (ps.policy.copies.empty())
    return full;
  const auto no_room = [bytes](const channel_stats &s) {
    if (s.closed || !s.declared || s.policy.full != channel_full::wait || s.queued == 0)
      return false;
    return s.policy.bytes ? s.bytes + bytes > s.policy.capacity : s.queued >= s.policy.capacity;
  };
  if (no_room(ps))
    return full;
  for (const std::string &c : ps.policy.copies)
    if (no_room(sched.get_channel_stats(c)))
      return "the channel '" + path + "' copies (tee:) into '" + c +
             "', which is full and waits for room (full: wait)";
  return "senders parked before this one wait on the channel '" + path +
         "' (full: wait, here or in a tee: copy)";
}

// ---------------------------------------------------------------------------
// IO-2: stdin, stdout and stderr (stdio_binding.h; docs/roadmap/ARIADNE_STDIO.md 5.1, 5.2)
// ---------------------------------------------------------------------------

// The binding of the process an intrinsic speaks for (running_process), or null: today's path.
stdio_ptr binding_of(const intrinsics_context *ctx) {
  const process *p = running_process(ctx);
  return p ? p->stdio : nullptr;
}

// A slot's use: a host-owned key's first declares design 6.4's default policy on it (so a program
// that never touches a name keeps IO-1's undeclared path, R8); a document's own channel gets its
// declared policy, as a msg verb's use does (declare_flow).
void use_slot(intrinsics_context *ctx, const stdio_binding &b, stdio_name n) {
  const stdio_slot &s = b[n];
  if (s.k != stdio_slot::kind::channel || !ctx->sched)
    return;
  if (s.host_owned) {
    if (b.mark_used(n))
      ctx->sched->declare_channel(s.key, default_stdio_policy(n));
    return;
  }
  b.mark_used(n);
  declare_flow(ctx, s.key);
}

// A msg verb's channel `name` when it is a stdio name this process has bound: its slot, with
// `which` and `hold` (the binding, kept alive) set. Null for every other name, and for a name
// that keeps today's path: an ordinary channel under the process's root.
const stdio_slot *bound_name(const intrinsics_context *ctx, const std::string &name,
                             stdio_name &which, stdio_ptr &hold) {
  if (!parse_stdio_name(name, which))
    return nullptr;
  hold = binding_of(ctx);
  if (!hold || !(*hold)[which].bound())
    return nullptr;
  return &(*hold)[which];
}

// Through a bound name stdout and stderr are send-only, stdin receive-only (5.3 item 3).
[[noreturn]] void wrong_direction(const char *verb, stdio_name n) {
  throw dsl_error("PermissionError",
                  std::string(verb) + ": this process's " + to_string(n) +
                      (n == stdio_name::in ? " is bound for reading: it receives, never sends"
                                           : " is bound for writing: it sends, never receives"));
}

// Count a message against the process's limits (max_messages, max_message_bytes), as msg-send
// counts its own.
void count_message(intrinsics_context *ctx, std::size_t bytes) {
  process *proc = nullptr;
  if (ctx->sched && ctx->sched->current_process())
    proc = ctx->sched->current_process().get();
  if (proc) {
    proc->message_count++;
    proc->message_bytes += bytes;
  }
  if (ctx->proc && ctx->proc.get() != proc) {
    ctx->proc->message_count++;
    ctx->proc->message_bytes += bytes;
  }
}

// What its time limit leaves the stepping process, for a park (6.1).
std::optional<double> park_time_left(intrinsics_context *ctx) {
  const process_ptr &p = ctx->sched->current_process();
  return p ? p->time_left(std::chrono::steady_clock::now()) : std::nullopt;
}

// (msg-send "stdout" payload [content-type]) through a bound name: the scheduler bus only (IO-Q7
// (a): no state node), the envelope msg-send makes, and msg-send's replies. A null slot takes it
// and drops it.
value_t send_on_bound(intrinsics_context *ctx, call_args args, const std::string &path,
                      const stdio_binding &b, stdio_name n) {
  if (n == stdio_name::in)
    wrong_direction("msg-send", n);
  const sent_payload sent = payload_to_send(args);
  const std::string &payload = sent.bytes();
  const stdio_slot &slot = b[n];
  if (slot.k == stdio_slot::kind::null)
    return make_dict({{"status", value_t(std::string("delivered"))}, {"path", value_t(path)}});
  require_sched(ctx, "msg-send");
  use_slot(ctx, b, n);
  const std::string &key = slot.key;
  const send_gate gate = ctx->sched->check_send(key, payload.size());
  if (gate == send_gate::closed)
    return refused_send(path, "closed");
  if (gate == send_gate::full)
    return refused_send(path, "full");
  int park_pid = -1;
  if (gate == send_gate::park) {
    park_pid = ctx->sched->current_pid();
    if (park_pid < 0 || !can_await(args.context()))
      throw dsl_error("RuntimeError",
                      "msg-send: " + why_send_waits(*ctx->sched, key, path, payload.size()) +
                          ", and a send here can't wait (in a generator's body, a native "
                          "function's call, or a lane that never parks)");
  }
  count_message(ctx, payload.size());
  value_t envelope = make_dict({{"status", value_t(std::string("delivered"))},
                                {"path", value_t(key)},
                                {"content_type", value_t(sent.content_type)},
                                {"payload", sent.received}});
  value_t reply =
      make_dict({{"status", value_t(std::string("delivered"))}, {"path", value_t(key)}});
  if (park_pid >= 0) {
    if (!ctx->sched->park_sender(park_pid, key, std::move(envelope), std::move(reply),
                                 park_time_left(ctx), nullptr)) // no state node (IO-Q7 (a))
      throw std::runtime_error("cannot suspend process " + std::to_string(park_pid));
    request_await(args.context(), {detail::send_wait_key(key), "msg-send", value_t()});
    return nil_value();
  }
  if (ctx->sched->deliver_to_receivers(key, envelope) == -1)
    return make_dict({{"status", value_t(std::string("error"))},
                      {"path", value_t(key)},
                      {"reason", value_t(std::string("ingress full"))}});
  return reply;
}

// print's or eprint's line (`which`: stdout or stderr) through a bound slot: one text/plain
// message with its newline, as msg-send's envelope. A closed channel raises RuntimeError with its
// code (IO-Q2 (a)); a full `wait` one parks the process, whose call raises the same way if the
// channel closes first; where it can't park (a generator's body, a host's own call) the line goes
// past the capacity (IO-Q3 (a)). A `drop` channel drops it and counts it; a `refuse` one raises.
// Not counted against the message limits: print is not a message the program sends.
void send_line(intrinsics_context *ctx, exec_context *cx, const stdio_binding &b, stdio_name which,
               std::string line) {
  const stdio_slot &slot = b[which];
  if (slot.k != stdio_slot::kind::channel || !ctx->sched)
    return; // null
  const char *verb = which == stdio_name::err ? "eprint" : "print";
  use_slot(ctx, b, which);
  const std::string &key = slot.key;
  line += '\n';
  const std::size_t bytes = line.size();
  const send_gate gate = ctx->sched->check_send(key, bytes);
  if (gate == send_gate::closed) {
    const channel_end *end = ctx->sched->channel_closed(key);
    throw dsl_exception(channel_closed_error(verb, end ? *end : channel_end{"done", {}}));
  }
  if (gate == send_gate::full)
    throw dsl_exception(stdio_refused_error(verb, key));
  value_t envelope = make_dict({{"status", value_t(std::string("delivered"))},
                                {"path", value_t(key)},
                                {"content_type", value_t(std::string("text/plain"))},
                                {"payload", value_t(std::move(line))}});
  if (gate == send_gate::park) {
    const int pid = ctx->sched->current_pid();
    if (pid >= 0 && cx && can_await(cx)) {
      // Parked behind the room a receive makes. The symbol reply (scheduler_base::park_sender)
      // gives the call nil once its line is queued, and raises at a close.
      if (!ctx->sched->park_sender(pid, key, std::move(envelope), value_t(symbol{verb}),
                                   park_time_left(ctx), nullptr)) // no state node (IO-Q7 (a))
        throw std::runtime_error("cannot suspend process " + std::to_string(pid));
      request_await(cx, {detail::send_wait_key(key), verb, value_t()});
      return;
    }
    ctx->sched->deliver_past_capacity(key, envelope);
    return;
  }
  ctx->sched->deliver_to_receivers(key, envelope);
}

// (read-line): the next stdin message's payload (a line, or a chunk in bytes mode), nil at
// stdin's end (after a done close, or a null slot), or with no binding (today's path: a host that
// gives a program no stdin). A line comes without its line end: a trailing "\n", and a "\r"
// before it (ARIADNE_STDIO.md 5.2); msg-recv on "stdin" gives the exact bytes. After any other
// close it raises RuntimeError with the code and reason. With nothing queued it parks the process
// until a line comes; where it can't park (a generator's body, a host's own call) it raises.
value_t intrinsic_read_line(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 0, "read-line");
  const stdio_ptr b = binding_of(ctx);
  if (!b || b->in.k != stdio_slot::kind::channel || !ctx->sched)
    return nil_value();
  use_slot(ctx, *b, stdio_name::in);
  const std::string &key = b->in.key;
  const auto payload = [](const value_t &msg) -> value_t {
    value_t line = msg;
    if (const dict_ptr *d = std::get_if<dict_ptr>(&msg.v)) {
      line = nil_value();
      if (*d)
        for (const auto &[k, v] : **d)
          if (k == "payload") {
            line = v;
            break;
          }
    }
    detail::strip_line_end(line);
    return line;
  };
  if (const std::optional<value_t> pending = ctx->sched->pop_pending_message(key))
    return payload(*pending);
  if (const channel_end *end = ctx->sched->channel_closed(key)) {
    if (end->code == "done")
      return nil_value();
    throw dsl_exception(channel_closed_error("read-line", *end));
  }
  const int pid = ctx->sched->current_pid();
  if (pid < 0 || !can_await(args.context()))
    throw dsl_error("RuntimeError", "read-line: no line waits on stdin, and a read here can't wait "
                                    "(in a generator's body, a native function's call, or a "
                                    "host's own call)");
  if (!ctx->sched->receive_message(pid, key))
    throw std::runtime_error("cannot suspend process " + std::to_string(pid));
  detail::await_request r{key, "read-line", value_t()};
  r.project = "payload";
  r.line = true;
  request_await(args.context(), std::move(r));
  return nil_value();
}

// (stdio): the process's binding as a dict (stdio_dict).
value_t intrinsic_stdio(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 0, "stdio");
  return stdio_dict(binding_of(ctx));
}

// msg-stats for a null slot: nothing queued, nothing sent, never closed.
value_t null_slot_stats() {
  const auto zero = value_t(int64_t{0});
  return make_dict({{"queued", zero},
                    {"bytes", zero},
                    {"capacity", zero},
                    {"unit", value_t(std::string("messages"))},
                    {"full", value_t(std::string("drop"))},
                    {"declared", value_t(false)},
                    {"closed", value_t(false)},
                    {"code", value_t()},
                    {"reason", value_t()},
                    {"null", value_t(true)}});
}

value_t intrinsic_msg_send(intrinsics_context *ctx, call_args args) {
  expect_min(args, 2, "msg-send");
  auto &path = as_string(args[0], "msg-send");
  {
    stdio_name which;
    stdio_ptr hold;
    if (bound_name(ctx, path, which, hold))
      return send_on_bound(ctx, args, path, *hold, which);
  }
  require_root(ctx, "msg-send");
  // §12 runtime enforcement (strict policy → throw if undeclared)
  enforce_channel_policy(ctx, path, "msg-send");
  // A channel the mount granted read-only is the document's to receive on, not to send on: refused
  // before anything is sent on either bus or counted (ARIADNE.md §8).
  bool granted_read_only = false;
  const std::string key = resolve_channel(ctx, path, &granted_read_only);
  if (granted_read_only)
    throw dsl_error("PermissionError", "msg-send: the channel '" + path +
                                           "' was granted read-only (mode: ro): this document "
                                           "may receive on it, not send on it");
  const sent_payload sent = payload_to_send(args);
  const std::string &payload = sent.bytes();
  const std::string &content_type = sent.content_type;
  const bool text = sent.text();
  // IO-1: a channel with a policy or an end answers first. Closed or full (refuse) is refused
  // before anything is sent on either bus or counted; full (wait) parks the sender below, once
  // its message is made. A key with neither is open, after one check.
  send_gate gate = send_gate::open;
  if (ctx->sched) {
    declare_flow(ctx, key);
    gate = ctx->sched->check_send(key, payload.size());
    if (gate == send_gate::closed)
      return refused_send(path, "closed");
    if (gate == send_gate::full)
      return refused_send(path, "full");
  }
  int park_pid = -1;
  if (gate == send_gate::park) {
    park_pid = ctx->sched->current_pid();
    if (park_pid < 0 || !can_await(args.context()))
      throw dsl_error("RuntimeError",
                      "msg-send: " + why_send_waits(*ctx->sched, key, path, payload.size()) +
                          ", and a send here can't wait (in a generator's body, a native "
                          "function's call, or a lane that never parks)");
  }
  // Update message counters on the currently executing process.
  process *proc = nullptr;
  if (ctx->sched && ctx->sched->current_process())
    proc = ctx->sched->current_process().get();
  if (proc) {
    proc->message_count++;
    proc->message_bytes += payload.size();
  }
  // Also update ctx->proc if it's a different object (for test fixtures).
  if (ctx->proc && ctx->proc.get() != proc) {
    ctx->proc->message_count++;
    ctx->proc->message_bytes += payload.size();
  }
  if (park_pid >= 0) {
    // IO-1: parked behind the room a receive makes. Its message goes on the state bus only once
    // it is admitted (admit, below), so a bus subscriber never sees one a close, a kill or the
    // time limit drops. Its msg-send returns {status, path} once the message is queued, or
    // closed at a close; with a time limit it waits at most what is left of it, and its process
    // then ends time_limit_exceeded (the action lane's cap, 6.1).
    //
    // The node is made now, as a send makes it, and held with its chain and the context's root
    // until the admission, which may come in another process's step (a data job holds its pins
    // the same way).
    auto pins = std::make_shared<cvc::pin_vector>(root_chain(ctx));
    const state_ptr node = make_node(ctx, path, pins.get());
    value_t envelope = make_dict({{"status", value_t(std::string("delivered"))},
                                  {"path", value_t(path)},
                                  {"content_type", value_t(content_type)},
                                  {"payload", sent.received}}); // as an open send's (below)
    value_t reply =
        make_dict({{"status", value_t(std::string("delivered"))}, {"path", value_t(path)}});
    // At its admission the state bus gets what an open send gives it: the text or the bytes the
    // envelope carries, or, for any other value, the CBOR made above, which the admission keeps
    // (the envelope then carries a value, not its bytes).
    send_admit_fn admit = [node, pins, content_type, binary = !text,
                           cbor = sent.cbor](value_t &msg, value_t &ack) {
      std::string status = "error";
      std::string resolved;
      try {
        const std::string *bus = &cbor;
        if (const value_t *body = field(msg, "payload"); body && cbor.empty()) {
          if (const auto *str = std::get_if<std::string>(&body->v))
            bus = str;
          else if (const auto *b = std::get_if<bytes_value>(&body->v))
            bus = &b->data;
        }
        const auto result = node->sendMessage(*bus, content_type, /*hop_budget=*/64, binary);
        status = result.status == cvc::state::send_message_result::status_kind::delivered
                     ? "delivered"
                     : "error";
        resolved = result.resolved_path;
      } catch (const std::exception &) {
        // The state bus's send failed (an allocation): the scheduler's message still goes, as a
        // send whose state-bus status is "error" does.
      }
      if (!resolved.empty()) {
        set_field(msg, "path", value_t(resolved));
        set_field(ack, "path", value_t(resolved));
      }
      set_field(msg, "status", value_t(status));
      set_field(ack, "status", value_t(status));
    };
    process *proc_now =
        ctx->sched->current_process() ? ctx->sched->current_process().get() : nullptr;
    const std::optional<double> left =
        proc_now ? proc_now->time_left(std::chrono::steady_clock::now()) : std::nullopt;
    if (!ctx->sched->park_sender(park_pid, key, std::move(envelope), std::move(reply), left,
                                 std::move(admit)))
      throw std::runtime_error("cannot suspend process " + std::to_string(park_pid));
    request_await(args.context(), {detail::send_wait_key(key), "msg-send", value_t()});
    return nil_value();
  }
  // The node, made when absent so we can send to it, held with its chain across sendMessage
  // (which reads its fullName()).
  chain_pins pins(ctx->pin_scratch);
  const state_ptr node = make_node(ctx, path, pins.get());
  auto result = node->sendMessage(payload, content_type, /*hop_budget=*/64, /*binary=*/!text);
  const std::string status_str =
      result.status == cvc::state::send_message_result::status_kind::delivered ? "delivered"
                                                                               : "error";

  // Deliver an ENVELOPE to receivers on this channel: {status, path, content_type, payload}, the
  // payload as sent_payload::received has it: a string stays a string, bytes stay bytes, an int
  // an int, and a list or dict is a copy the sender does not share. The SCHEDULER key is
  // chroot-scoped (resolve_channel); the state-side sendMessage above stays on the raw path — the
  // two buses are independent, as before.
  bool refused = false;
  if (ctx->sched) {
    std::vector<std::pair<std::string, value_t>> env_entries;
    env_entries.emplace_back("status", value_t(status_str));
    env_entries.emplace_back("path", value_t(result.resolved_path));
    env_entries.emplace_back("content_type", value_t(content_type));
    env_entries.emplace_back("payload", sent.received);
    // -1: the key's home, in another group, refused it at its ingress cap (S2-Q10).
    refused = ctx->sched->deliver_to_receivers(key, make_dict(std::move(env_entries))) == -1;
  }

  // Return value to the SENDER: {status, path} — unchanged contract (callers/tests rely on this),
  // and {status "error", path, reason "ingress full"} when the home refused it (S2-Q10, MS-10).
  std::vector<std::pair<std::string, value_t>> ret_entries;
  ret_entries.emplace_back("status", value_t(refused ? std::string("error") : status_str));
  ret_entries.emplace_back("path", value_t(result.resolved_path));
  if (refused)
    ret_entries.emplace_back("reason", value_t(std::string("ingress full")));
  return make_dict(std::move(ret_entries));
}

value_t intrinsic_msg_recv(intrinsics_context *ctx, call_args args) {
  expect_exact(args, 1, "msg-recv");
  require_sched(ctx, "msg-recv");
  // An async call's future delivers no message: receiving it is awaiting it.
  if (is_async_future(args[0]))
    return intrinsic_await(ctx, args);
  // Accept a future handle {"__future__": chan} (from an async producer like (http-get-async)) OR a
  // raw channel string. A future's channel is an already-resolved '#'-channel (policy-exempt); a
  // raw string goes through §12 policy + chroot-scoping as before.
  std::string ch;
  if (const std::optional<std::string> fchan = future_channel_of(args[0])) {
    enforce_sandbox_channel(ctx, *fchan, /*resolved=*/true, "msg-recv");
    ch = *fchan;
  } else {
    const std::string &raw = as_string(args[0], "msg-recv");
    stdio_name which;
    stdio_ptr hold;
    if (const stdio_slot *slot = bound_name(ctx, raw, which, hold)) {
      if (which != stdio_name::in)
        wrong_direction("msg-recv", which);
      if (slot->k == stdio_slot::kind::null)
        return nil_value(); // stdin's end
      use_slot(ctx, *hold, which);
      ch = slot->key;
    } else {
      enforce_channel_policy(ctx, raw, "msg-recv");
      ch = resolve_channel(ctx, raw);
    }
  }

  int pid = ctx->sched->current_pid();
  if (pid < 0)
    pid = ctx->pid; // fallback for unit-test contexts
  process *proc = nullptr;
  if (ctx->sched->current_process())
    proc = ctx->sched->current_process().get();
  else if (ctx->proc)
    proc = ctx->proc.get();

  return park_on_channel(ctx->sched, proc, pid, ch, "msg-recv");
}

value_t intrinsic_msg_pending(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "msg-pending");
  require_sched(ctx, "msg-pending");
  const std::string &raw = as_string(args[0], "msg-pending");
  stdio_name which;
  stdio_ptr hold;
  if (const stdio_slot *slot = bound_name(ctx, raw, which, hold)) {
    if (which != stdio_name::in)
      wrong_direction("msg-pending", which);
    if (slot->k == stdio_slot::kind::null)
      return value_t(int64_t{0});
    use_slot(ctx, *hold, which);
    return value_t(static_cast<int64_t>(ctx->sched->pending_message_count(slot->key)));
  }
  enforce_channel_policy(ctx, raw, "msg-pending");  // §12 runtime enforcement (strict → throw)
  const std::string ch = resolve_channel(ctx, raw); // §12 chroot-scoped scheduler key
  return value_t(static_cast<int64_t>(ctx->sched->pending_message_count(ch)));
}

// (msg-close ch [code [reason]]) (IO-1, channel_flow.h): end the channel with room-stream-close's
// code (done unless given) and reason. Receivers drain what is queued; then msg-recv gives nil
// after done, and raises RuntimeError with the code and reason after any other code. Every
// process parked on it wakes, and a later send returns {status "error" reason "closed"}. #t when
// it was open, #f when it was closed already.
value_t intrinsic_msg_close(intrinsics_context *ctx, std::span<const value_t> args) {
  if (args.empty() || args.size() > 3)
    throw dsl_error("TypeError",
                    "msg-close: expected 1 to 3 arguments, got " + std::to_string(args.size()));
  require_sched(ctx, "msg-close");
  const std::string &raw = as_string(args[0], "msg-close");
  stdio_name which;
  stdio_ptr hold;
  const stdio_slot *slot = bound_name(ctx, raw, which, hold);
  if (slot && slot->k == stdio_slot::kind::null)
    return value_t(false); // nothing to close
  bool granted_read_only = false;
  std::string key;
  if (slot) {
    if (slot->read_only) // spawn-opts gave it a read-only grant as stdin: no more than its owner
      throw dsl_error("PermissionError",
                      "msg-close: this process's " + raw +
                          " is a channel granted read-only (mode: ro): it may be received on, "
                          "not closed");
    use_slot(ctx, *hold, which);
    key = slot->key;
  } else {
    enforce_channel_policy(ctx, raw, "msg-close");
    key = resolve_channel(ctx, raw, &granted_read_only);
  }
  if (granted_read_only)
    throw dsl_error("PermissionError", "msg-close: the channel '" + raw +
                                           "' was granted read-only (mode: ro): this document "
                                           "may receive on it, not close it");
  if (key.find('#') != std::string::npos)
    throw dsl_error("ValueError", "msg-close: '" + raw +
                                      "' is a runtime channel (it has a '#'), which can't be "
                                      "closed");
  const std::string code = args.size() > 1 ? as_string(args[1], "msg-close") : "done";
  if (!is_channel_close_code(code))
    throw dsl_error("ValueError", "msg-close: the code '" + code +
                                      "' is not one of done, refused, flow, gone, limit, error");
  const std::string reason = args.size() > 2 ? as_string(args[2], "msg-close") : std::string();
  declare_flow(ctx, key);
  const int r = ctx->sched->close_channel(key, code, reason);
  if (r < 0)
    throw dsl_error("RuntimeError", "msg-close: the channel '" + raw +
                                        "' is kept by another group (its home), so it can't be "
                                        "closed from here");
  return value_t(r == 1);
}

// (msg-stats ch) (IO-1): {queued bytes capacity unit full declared closed code reason}, and
// {sent dropped refused waited senders} once the channel has a policy or an end; only
// {queued remote #t} for a key another group keeps.
value_t intrinsic_msg_stats(intrinsics_context *ctx, std::span<const value_t> args) {
  expect_exact(args, 1, "msg-stats");
  require_sched(ctx, "msg-stats");
  const std::string &raw = as_string(args[0], "msg-stats");
  stdio_name which;
  stdio_ptr hold;
  std::string key;
  if (const stdio_slot *slot = bound_name(ctx, raw, which, hold)) {
    if (slot->k == stdio_slot::kind::null)
      return null_slot_stats();
    use_slot(ctx, *hold, which);
    key = slot->key;
  } else {
    enforce_channel_policy(ctx, raw, "msg-stats");
    key = resolve_channel(ctx, raw);
  }
  declare_flow(ctx, key);
  const channel_stats st = ctx->sched->get_channel_stats(key);
  const auto count = [](std::uint64_t n) { return value_t(static_cast<int64_t>(n)); };
  if (st.remote) // its policy and end are at its home: only its queue is known here
    return make_dict({{"queued", count(st.queued)}, {"remote", value_t(true)}});
  std::vector<std::pair<std::string, value_t>> out;
  out.emplace_back("queued", count(st.queued));
  out.emplace_back("bytes", count(st.bytes));
  out.emplace_back("capacity", count(st.policy.capacity));
  out.emplace_back("unit", value_t(std::string(st.policy.bytes ? "bytes" : "messages")));
  out.emplace_back("full", value_t(std::string(to_string(st.policy.full))));
  out.emplace_back("copies", count(st.policy.copies.size())); // IO-1b: its tee's
  out.emplace_back("declared", value_t(st.declared));
  out.emplace_back("closed", value_t(st.closed));
  out.emplace_back("code", st.closed ? value_t(st.end.code) : value_t());
  out.emplace_back("reason", st.closed ? value_t(st.end.reason) : value_t());
  if (st.state) {
    out.emplace_back("sent", count(st.sent));
    out.emplace_back("dropped", count(st.dropped));
    out.emplace_back("refused", count(st.refused));
    out.emplace_back("waited", count(st.waited));
    out.emplace_back("senders", count(st.senders));
  }
  return make_dict(std::move(out));
}

} // anonymous namespace

execute_options detail::restore_options(intrinsics_context *ctx, std::span<const value_t> args,
                                        bool &clamped) {
  return child_options(ctx, args, "restore", /*share_account=*/true, clamped);
}

// ---------------------------------------------------------------------------
// IO-2: the binding's dict, spawn-opts' "stdio", and the bound print
// ---------------------------------------------------------------------------

value_t stdio_dict(const stdio_ptr &b) {
  const auto one = [&b](stdio_name n) -> value_t {
    if (!b)
      return value_t();
    const stdio_slot &s = (*b)[n];
    switch (s.k) {
    case stdio_slot::kind::null:
      return value_t(std::string("null"));
    case stdio_slot::kind::channel:
      return value_t(s.key);
    case stdio_slot::kind::host:
      break;
    }
    return value_t();
  };
  return make_dict({{"stdin", one(stdio_name::in)},
                    {"stdout", one(stdio_name::out)},
                    {"stderr", one(stdio_name::err)}});
}

stdio_ptr parse_spawn_stdio(intrinsics_context *ctx, const value_t &opt, const stdio_ptr &parent,
                            const char *who) {
  const dict_ptr *d = std::get_if<dict_ptr>(&opt.v);
  if (!d)
    throw dsl_error("TypeError", std::string(who) +
                                     ": its \"stdio\" option is a dict of stdin, stdout and "
                                     "stderr, got " +
                                     opt.type_name());
  const auto writes = [](stdio_name n) { return n != stdio_name::in; };
  stdio_slot slots[3];
  if (parent)
    for (const stdio_name n : {stdio_name::in, stdio_name::out, stdio_name::err})
      slots[static_cast<int>(n)] = (*parent)[n];
  bool changed = false;
  if (*d)
    for (const auto &[k, v] : **d) {
      stdio_name n;
      if (!parse_stdio_name(k, n))
        throw dsl_error("ValueError",
                        std::string(who) + ": '" + k + "' is not one of stdin, stdout and stderr");
      const std::string where = std::string(who) + ": " + k;
      if (v.is_nil())
        continue; // the caller's slot, as (stdio) gives a slot that keeps today's path
      const std::string *name = std::get_if<std::string>(&v.v);
      if (!name)
        throw dsl_error("TypeError", where +
                                         " takes \"inherit\", \"null\", a stdio name or a "
                                         "channel name, got " +
                                         v.type_name());
      if (*name == "inherit")
        continue;
      stdio_slot &slot = slots[static_cast<int>(n)];
      changed = true;
      if (*name == "null") {
        slot = stdio_slot::null();
        continue;
      }
      // The caller's own slot, by its name: the same direction only (stdin reads; stdout and
      // stderr write).
      if (stdio_name from; parse_stdio_name(*name, from)) {
        if (writes(from) != writes(n))
          throw dsl_error("PermissionError", where + " can't be the caller's " + *name +
                                                 " (stdin reads; stdout and stderr write)");
        slot = parent ? (*parent)[from] : stdio_slot::host();
        continue;
      }
      // A key of the caller's own binding, as (stdio) gives it: taken back as that slot, of the
      // same direction, so it widens nothing (S2).
      bool own = false;
      if (parent)
        for (const stdio_name m : {stdio_name::in, stdio_name::out, stdio_name::err}) {
          const stdio_slot &ps = (*parent)[m];
          if (ps.k != stdio_slot::kind::channel || ps.key != *name)
            continue;
          if (writes(m) != writes(n))
            throw dsl_error("PermissionError", where + " can't be '" + *name + "', the caller's " +
                                                   to_string(m) +
                                                   " (stdin reads; stdout and stderr write)");
          slot = ps;
          own = true;
          break;
        }
      if (own)
        continue;
      // A channel the caller could use that way, checked as msg-send and msg-recv check it.
      if (name->find('#') != std::string::npos)
        throw dsl_error("ValueError", where + " can't be '" + *name +
                                          "': a runtime channel (it has a '#') is the "
                                          "runtime's, never a child's stdio");
      enforce_channel_policy(ctx, *name, who);
      bool granted_read_only = false;
      std::string key = resolve_channel(ctx, *name, &granted_read_only);
      if (granted_read_only && writes(n))
        throw dsl_error("PermissionError", where + " can't be '" + *name +
                                               "': it was granted read-only (mode: ro), so the "
                                               "caller may receive on it, never send on it");
      // A read-only grant may be stdin, and stays read-only there: the child can't close it.
      slot = stdio_slot::channel(std::move(key), /*host_owned=*/false, granted_read_only);
    }
  if (!changed)
    return parent; // the same binding: its slots' first uses are recorded once
  if (!slots[0].bound() && !slots[1].bound() && !slots[2].bound())
    return nullptr; // today's path
  return std::make_shared<const stdio_binding>(slots[0], slots[1], slots[2]);
}

native_fn make_stdio_print(intrinsics_context *ctx, stdio_name which, print_sink unbound) {
  return [ctx, which, unbound = std::move(unbound)](call_args args) -> value_t {
    stdio_ptr b = binding_of(ctx);
    if (!b || !(*b)[which].bound())
      return print_line(args, unbound); // today's path (R7)
    if ((*b)[which].k == stdio_slot::kind::null)
      return nil_value();
    exec_context *cx = args.context();
    return print_line(args, [ctx, cx, which, b = std::move(b)](std::string line) {
      send_line(ctx, cx, *b, which, std::move(line));
    });
  };
}

// ---------------------------------------------------------------------------
// Registration
// ---------------------------------------------------------------------------

namespace {
// constexpr, so read-only data with no guard: no process-wide state (tools/singleton_scan).
constexpr std::array<std::string_view, 6> kSpawnVerbs = {
    "spawn", "spawn-opts", "fork", "restore", "spawn-isolated", "spawn-isolated-opts"};
} // namespace

std::span<const std::string_view> spawn_verbs() noexcept { return kSpawnVerbs; }

bool is_spawn_verb(std::string_view name) noexcept {
  return std::find(kSpawnVerbs.begin(), kSpawnVerbs.end(), name) != kSpawnVerbs.end();
}

bool is_isolated_spawn_verb(std::string_view name) noexcept {
  return name == "spawn-isolated" || name == "spawn-isolated-opts";
}

void register_intrinsics(environment_ptr env, intrinsics_context *ctx) {
  // `paths` marks the arguments that are state paths (path_native): @a.b written there is the
  // path, not a read of the node.
  auto reg = [&](const std::string &name, auto fn, std::uint32_t paths = 0) {
    builtins::register_fn(
        env, name, with_path_args([ctx, fn](call_args args) { return fn(ctx, args); }, paths));
  };
  constexpr std::uint32_t kPath = 1; // argument 0 is a state path

  // State tree
  reg("state-get", intrinsic_state_get, kPath);
  reg("state-set", intrinsic_state_set, kPath);
  reg("state-children", intrinsic_state_children, kPath);
  reg("state-exists", intrinsic_state_exists, kPath);
  reg("state-child-names", intrinsic_state_child_names, kPath);
  reg("state-info", intrinsic_state_info, kPath);
  reg("state-set-typed", intrinsic_state_set_typed, kPath);
  reg("state-ref", intrinsic_state_ref, kPath);
  reg("state-put", intrinsic_state_put, kPath);
  reg("state-delete", intrinsic_state_delete, kPath);
  reg("state-data-get", intrinsic_state_data_get, kPath);
  reg("state-data-set", intrinsic_state_data_set, kPath);
  reg("state-json", intrinsic_state_json, kPath);
  reg("state-from-json", intrinsic_state_from_json, kPath);
  reg("state-set-tree", intrinsic_state_set_tree, kPath);
  reg("state-root-path", intrinsic_state_root_path);
  reg("state-watch", intrinsic_state_watch, kPath);
  reg("state-unwatch", intrinsic_state_unwatch);
  reg("state-incr", intrinsic_state_incr, kPath);
  reg("state-cas", intrinsic_state_cas, kPath);
  reg("state-swap", intrinsic_state_swap, kPath);

  // Scheduler
  reg("spawn", intrinsic_spawn);
  reg("spawn-isolated", intrinsic_spawn_isolated);
  reg("spawn-opts", intrinsic_spawn_opts);                   // IO-2
  reg("spawn-isolated-opts", intrinsic_spawn_isolated_opts); // IO-2
  reg("fork", intrinsic_fork);
  reg("self-pid", intrinsic_self_pid);
  reg("self-uid", intrinsic_self_uid);
  reg("kill", intrinsic_kill);
  reg("pause", intrinsic_pause);
  reg("resume", intrinsic_resume);
  reg("sleep", intrinsic_sleep);
  reg("await", intrinsic_await);
  reg("await-all", intrinsic_await_all);
  reg("ps", intrinsic_ps);
  reg("inspect", intrinsic_inspect);

  // Resource queries
  reg("memory-usage", intrinsic_memory_usage);
  reg("memory-limit", intrinsic_memory_limit);
  reg("time-elapsed", intrinsic_time_elapsed);
  reg("time-limit", intrinsic_time_limit);
  reg("message-count", intrinsic_message_count);
  reg("message-limit", intrinsic_message_limit);
  reg("message-bytes", intrinsic_message_bytes);
  reg("message-bytes-limit", intrinsic_message_bytes_limit);
  reg("step-count", intrinsic_step_count);
  reg("budget-usage", intrinsic_budget_usage);

  // The wall clock
  reg("time-now", intrinsic_time_now);

  // System identity
  reg("cluster-id", intrinsic_cluster_id);
  reg("node-id", intrinsic_node_id);
  reg("scheduler-stats", intrinsic_scheduler_stats);

  // @path++ and @path--: state-incr giving the number before
  reg("state-fetch-incr", intrinsic_state_fetch_incr, kPath);

  // Expiry
  reg("state-expire", intrinsic_state_expire, kPath);
  reg("state-expire-at", intrinsic_state_expire_at, kPath);
  reg("state-has-expiry", intrinsic_state_has_expiry, kPath);
  reg("state-is-expired", intrinsic_state_is_expired, kPath);
  reg("state-clear-expiry", intrinsic_state_clear_expiry, kPath);
  reg("state-sweep-expired", intrinsic_state_sweep, kPath);

  // Messaging
  reg("msg-send", intrinsic_msg_send, kPath);
  reg("msg-recv", intrinsic_msg_recv, kPath);
  reg("msg-pending", intrinsic_msg_pending, kPath);
  reg("msg-close", intrinsic_msg_close, kPath); // IO-1
  reg("msg-stats", intrinsic_msg_stats, kPath); // IO-1

  // stdin, stdout and stderr (IO-2): print and eprint over the builtins, through the binding
  builtins::register_fn(env, "print", make_stdio_print(ctx, stdio_name::out, [](std::string l) {
                          print_to_stdout(std::move(l));
                        }));
  builtins::register_fn(env, "eprint", make_stdio_print(ctx, stdio_name::err, [](std::string l) {
                          print_to_stderr(std::move(l));
                        }));
  reg("read-line", intrinsic_read_line);
  reg("stdio", intrinsic_stdio);

  // Locks: with-lock, locks-held, lock-query, %lock-wait; set-priority, get-priority
  // (docs/STATE_EXEC_LOCKS.md)
  detail::register_lock_intrinsics(env, ctx);

  // A process moved by a program: snapshot, restore (docs/STATE_EXEC_DEVELOPER_GUIDE.md 9)
  detail::register_snapshot_intrinsics(env, ctx);
}

std::function<spawn_setup(const intrinsics_context &)> make_spawn_context(
    environment_ptr base,
    std::function<void(const environment_ptr &, intrinsics_context &)> after_register) {
  return make_spawn_context(std::move(base), std::move(after_register), spawn_flags{});
}

std::function<spawn_setup(const intrinsics_context &)> make_spawn_context(
    environment_ptr base,
    std::function<void(const environment_ptr &, intrinsics_context &)> after_register,
    spawn_flags flags) {
  // Its own default base is frozen once built (S3-Q4): only its construction writes it, and
  // freezing changes set and set_existing, not lookups. Its children are movable over that base
  // with no hook (MV-1), or when the host promises it (S3-Q5).
  const bool movable = flags.movable || (!base && !after_register);
  if (!base) {
    base = builtins::make_default_environment();
    base->frozen = true;
  }
  return [base = std::move(base), after_register = std::move(after_register),
          movable](const intrinsics_context &parent) {
    auto child = std::make_shared<intrinsics_context>();
    // The scheduler running the parent, never a movable parent's forwarder (SI-5): a plain spawn's
    // child stays in the parent's group when the parent moves on or is reaped.
    child->sched = parent.sched ? &parent.sched->resolved() : nullptr;
    child->host = parent.host; // the same group's async host (td 4.15)
    child->root = parent.root;
    child->root_pins = parent.root_pins;
    child->tracker = parent.tracker;
    child->root_path = parent.root_path;
    child->uid = parent.uid;
    child->cluster_id = parent.cluster_id;
    child->node_id = parent.node_id;
    child->channels = parent.channels;
    child->document = parent.document;
    child->lock_default_timeout = parent.lock_default_timeout;
    child->lock_wait_allowed = parent.lock_wait_allowed;
    child->spawn_context = parent.spawn_context; // grandchildren get one too
    // A placeholder, as hosts give: the intrinsics act for the running process.
    child->proc = make_process();
    child->pid = -1;
    environment_ptr env = environment::extend(base);
    register_intrinsics(env, child.get());
    if (after_register)
      after_register(env, *child);
    intrinsics_context *const own = child.get();
    return spawn_setup{env, std::move(child), {}, movable, own};
  };
}

namespace detail {

namespace {
// `digits` (a decimal digit string) plus `dir` (+1 or -1) in the last place, or "" when that
// changes how many digits it has.
std::string step_last_digit(std::string digits, int dir) {
  for (std::size_t i = digits.size(); i-- > 0;) {
    if (dir > 0 && digits[i] == '9') {
      digits[i] = '0';
    } else if (dir < 0 && digits[i] == '0') {
      digits[i] = '9';
    } else {
      digits[i] = static_cast<char>(digits[i] + dir);
      return digits[0] == '0' ? std::string() : digits;
    }
  }
  return std::string();
}
} // namespace

std::string format_number_shortest_fallback(double d) {
  if (std::isnan(d))
    return std::signbit(d) ? "-nan" : "nan";
  if (std::isinf(d))
    return d < 0 ? "-inf" : "inf";
  const std::string sign = std::signbit(d) ? "-" : "";
  const double mag = std::fabs(d);
  if (mag == 0)
    return sign + "0";

  // The shortest digits that read back as `mag`, and the power of ten of the first. %.*e gives
  // the correctly rounded p digits. Where `mag` sits at a power of two its rounding interval is
  // lopsided, so those may miss while the p-digit neighbour on the other side reads back: that
  // one is then the shortest, and the one to_chars writes. Candidates are read back as
  // "<digits>e<exp>", with no radix character, so the locale does not matter.
  std::string digits;
  int exp10 = 0;
  for (int p = 1; p <= 17 && digits.empty(); ++p) {
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*e", p - 1, mag);
    std::string m;
    const char *c = buf;
    for (; *c && *c != 'e' && *c != 'E'; ++c)
      if (*c >= '0' && *c <= '9')
        m += *c;
    const int e = *c ? std::atoi(c + 1) : 0;
    const auto reads_back = [&](const std::string &cand) {
      const std::string text = cand + "e" + std::to_string(e - (p - 1));
      return std::strtod(text.c_str(), nullptr) == mag;
    };
    for (const std::string &cand : {m, step_last_digit(m, -1), step_last_digit(m, +1)})
      if (!cand.empty() && reads_back(cand)) {
        digits = cand;
        exp10 = e;
        break;
      }
  }
  while (digits.size() > 1 && digits.back() == '0')
    digits.pop_back();

  const int n = static_cast<int>(digits.size());
  const int ae = exp10 < 0 ? -exp10 : exp10;
  std::string sci = digits.substr(0, 1);
  if (n > 1)
    sci += "." + digits.substr(1);
  sci += std::string(exp10 < 0 ? "e-" : "e+") + (ae < 10 ? "0" : "") + std::to_string(ae);
  std::string fixed;
  if (exp10 >= n - 1) {
    // A whole number. Its exact digits are as long as the shortest digits padded with zeros, and
    // of texts of one length to_chars writes the closest, so the exact value (%.0f prints it, and
    // has no radix character).
    char whole[400];
    std::snprintf(whole, sizeof(whole), "%.0f", mag);
    fixed = whole;
  } else if (exp10 >= 0)
    fixed = digits.substr(0, exp10 + 1) + "." + digits.substr(exp10 + 1);
  else
    fixed = "0." + std::string(static_cast<std::size_t>(-exp10 - 1), '0') + digits;
  return sign + (fixed.size() <= sci.size() ? fixed : sci);
}

} // namespace detail

std::string format_number_shortest(double d) {
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
  char buf[32];
  const auto r = std::to_chars(buf, buf + sizeof(buf), d);
  return std::string(buf, r.ptr);
#else
  return detail::format_number_shortest_fallback(d);
#endif
}

void apply_chroot(intrinsics_context &ctx, cvc::state &tree_root, const std::string &root_path) {
  ctx.root = &tree_root;
  pin_root_chain(ctx);
  if (root_path.empty()) {
    ctx.root_path.clear();
    return;
  }
  // Navigate or create the subtree node, pinned with the chain down to it (td 4.8), once here
  // rather than per call.
  const state_ptr top = ctx.root_pins.back();
  const state_ptr node = tree_root.sharedChild(top, root_path, &ctx.root_pins);
  ctx.root = node.get();
  ctx.root_path = root_path;
}

cvc::state &pinned_root(intrinsics_context *ctx) {
  // One compare per call; a host that assigned `root` directly (or moved it) is pinned here.
  if (ctx->root_pins.empty() || ctx->root_pins.back().get() != ctx->root) {
    if (!ctx->root)
      throw std::runtime_error("no state root bound");
    pin_root_chain(*ctx);
  }
  return *ctx->root;
}

std::string resolve_channel_key(const std::string &root_path, const std::string &channel) {
  if (channel.find('#') != std::string::npos)
    return channel; // runtime-internal channel (tick/key/pointer) — never scoped
  if (!channel.empty() && channel.front() == '/')
    return channel.substr(1); // explicit app-root-global (the '/' escape; the loader gates its use)
  if (root_path.empty())
    return channel; // root scope: identity — backward-compatible with every raw-key msg-* caller
  return root_path + cvc::state::SEPARATOR + "channels" + cvc::state::SEPARATOR + channel;
}

void enforce_sandbox_channel(const intrinsics_context *ctx, const std::string &channel,
                             bool resolved, const char *verb) {
  if (!ctx || !ctx->channels || ctx->channels->sandbox.empty())
    return;
  const channel_policy &p = *ctx->channels;
  const auto refuse = [&](const std::string &why) {
    throw dsl_error("PermissionError", std::string(verb) + ": the channel '" + channel + "' " +
                                           why + ", and a sandboxed document (" + p.sandbox +
                                           ") reaches only its own (ARIADNE_SHELL.md 4.12)");
  };
  if (channel.find('#') != std::string::npos) {
    if (!p.own_hash || !p.own_hash(channel))
      refuse("is the runtime's or another program's");
    return;
  }
  if (!resolved) {
    if (!channel.empty() && channel.front() == '/')
      refuse("is global to the app");
    return; // private to its root (resolve_channel), or a link its document was granted
  }
  // A channel future's key, resolved already: under its own root.
  const std::string &root = ctx->root_path;
  if (root.empty() || channel.size() <= root.size() || channel.compare(0, root.size(), root) != 0 ||
      channel[root.size()] != cvc::state::SEPARATOR[0])
    refuse("is outside its scope");
}

std::string copy_target_refusal(const channel_policy &policy, const std::string &channel) {
  // The checks msg-send makes of the channel a program names, with the declaration enforced.
  channel_policy p;
  p.enforce = true;
  p.declared = policy.declared;
  p.global = policy.global;
  p.sandbox = policy.sandbox;
  p.own_hash = policy.own_hash;
  intrinsics_context ctx;
  ctx.channels = &p;
  try {
    enforce_sandbox_channel(&ctx, channel, /*resolved=*/false, "tee");
  } catch (const std::exception &e) {
    return e.what();
  }
  try {
    enforce_channel_policy(&ctx, channel, "tee");
  } catch (const std::exception &) {
    return !channel.empty() && channel.front() == '/'
               ? "'" + channel + "' is not a declared global (declare it with global: true)"
               : "'" + channel + "' is not a declared channel (declare it in channels:)";
  }
  return {};
}

value_t make_future(const std::string &channel) {
  return make_dict({{"__future__", value_t(channel)}});
}

std::optional<std::string> future_channel_of(const value_t &v) {
  const dict_ptr *dp = std::get_if<dict_ptr>(&v.v);
  if (!dp || !*dp)
    return std::nullopt;
  const std::vector<std::pair<std::string, value_t>> &entries = **dp;
  // An async call's future (async_host.h) has its handle as a second entry.
  if (entries.empty() || entries.size() > 2 || entries[0].first != "__future__" ||
      (entries.size() == 2 && !is_async_future(v)))
    return std::nullopt;
  const std::string *chan = std::get_if<std::string>(&entries[0].second.v);
  if (!chan)
    return std::nullopt;
  return *chan;
}

value_t park_on_channel(scheduler_base *sched, process *proc, int pid, const std::string &ch) {
  return park_on_channel(sched, proc, pid, ch, nullptr);
}

value_t park_on_channel(scheduler_base *sched, process *proc, int pid, const std::string &ch,
                        const char *verb) {
  // A message that arrived before the park is returned without suspending: first the process inbox,
  // then the scheduler's per-channel pending queue.
  if (proc && !proc->inbox.empty()) {
    value_t msg = std::move(proc->inbox.front());
    proc->inbox.pop();
    return msg;
  }
  if (const std::optional<value_t> pending = sched->pop_pending_message(ch))
    return *pending;
  // IO-1: a closed channel, drained, gives nil after done and raises after any other code.
  if (verb)
    if (const channel_end *end = sched->channel_closed(ch)) {
      if (end->code == "done")
        return nil_value();
      throw dsl_exception(channel_closed_error(verb, *end));
    }

  // A park needs an ENCLOSING frame to receive the value deliver_to_receivers patches in. During
  // the native call the apply frame is on top of the stack; size 1 means it is the ONLY frame — a
  // top-level call whose pop would empty the stack (done=true) and skip the patch, leaving a
  // done-and-waiting zombie. (size 0 == a direct unit-test call with no evaluator frames — allowed;
  // the test drives delivery itself.)
  if (proc && proc->state.stack.size() == 1)
    throw std::runtime_error("cannot suspend a top-level call (no enclosing expression to receive "
                             "the value); wrap it, e.g. bind the result or use (begin …)");

  if (!sched->receive_message(pid, ch))
    throw std::runtime_error("cannot suspend process " + std::to_string(pid));
  // Nil placeholder — deliver_to_receivers overwrites the enclosing frame's results.back() with the
  // delivered value when the message arrives on `ch`.
  return nil_value();
}

} // namespace cvc::state_exec

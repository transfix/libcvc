/**
 * @file intrinsics.h
 * @brief State-tree and system intrinsic functions for the DSL.
 *
 * Provides the intrinsic functions that bridge DSL programs to the
 * cvc::state tree (get/set/children/exists/delete, data, json, watch,
 * expiry, and the atomic single-node updates state-incr, state-cas and
 * state-swap), scheduler operations (spawn/fork/kill/pause/resume/sleep/
 * await/ps/inspect), resource queries, system identity and messaging
 * (msg-send/msg-recv/msg-pending). register_intrinsics() lists them.
 */
#ifndef CVC_STATE_EXEC_INTRINSICS_H
#define CVC_STATE_EXEC_INTRINSICS_H

#include <boost/shared_ptr.hpp>
#include <cstring> // std::strcmp — document_scope's cross-module-stable type tag compare
#include <cvc/state/state.h> // cvc::pin_vector
#include <cvc/state/state_exec/builtins.h>     // print_sink (make_stdio_print)
#include <cvc/state/state_exec/channel_flow.h> // channel_policy::flow
#include <cvc/state/state_exec/stdio_binding.h> // stdio_ptr (IO-2)
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cvc {
class state;
}

namespace cvc::state_exec {

class async_host;
class scheduler_base;
class memory_tracker;
struct process;

/// Where a provider's natives may run (docs/STATE_EXEC_THREADED.md 4.9; S1-Q7), registered per
/// provider. In group 0 (the app scheduler) and in a host-affinity group, every kind is installed
/// as it is, and runs on the host thread. In an `any` group, which a pool worker may pump:
/// - `any`: installed as it is; it runs on whatever thread pumps the group, so it touches only
///   its own context, thread-safe tables and the tree through pinned lookups;
/// - `host_proxied`: installed as a wrapper that runs its body on the host thread, through the
///   pool's host-call queue (exec_pool::run_on_host), its process resuming at the group's next
///   pump; inline when the thread calling it is the pump_all's caller or no pump_all is active;
/// - `host_only`: not installed, so a call is a NameError.
/// A provider's bindings that are not natives (constants) go into an `any` group's env as they
/// are, so each is made fresh for every env, or is immutable: two groups' programs must never share
/// a mutable value (td 4.3). A `host_proxied` provider binds synchronous natives only.
enum class provider_affinity { any, host_proxied, host_only };

/// Runtime context available to DSL intrinsics.
///
/// Each process receives an intrinsics_context binding it to the scheduler,
/// state tree root, and its own process record.  Intrinsics capture a
/// pointer to this context via closure.
///
/// Ownership model:
///   - sched, root, tracker: non-owning raw pointers to objects whose
///     lifetime is guaranteed to exceed the context (the scheduler owns
///     the tracker, and the cvc::app owns the state root).
///   - proc: shared_ptr so the process survives even if the scheduler
///     removes it from its map (e.g. after a kill); this prevents
///     dangling-pointer bugs on map rehash or process removal.
// §12 channel enforcement (the runtime backstop for DYNAMIC channel names the load-time lint can't
// see). A host (the Ariadne Runtime) installs this on each action/resident context from a
// document's channels:/lint: declaration. When `enforce` (strict mode), a msg-* is refused unless
// its channel is a '#'-runtime channel, a declared channel, a declared app-root-global (for a
// '/'-ref), or granted via a planted transparent-link (throw, caught fail-safe). In warn/off mode
// the host leaves `enforce` false — the load lint already surfaced those. Empty/absent = permissive
// (non-Ariadne state_exec, or a document with no channels: block).
struct channel_policy {
  bool enforce = false;              // strict: throw on an undeclared channel
  bool quiet = false;                // advisory; the load-time lint owns the "relaxed" notices
  std::vector<std::string> declared; // channel names the document declared
  std::vector<std::string> global;   // declared app-root-globals (the '/'-escape allowlist)
  // A sandboxed program's policy (a document from a file or the network, docs/roadmap/
  // ARIADNE_SHELL.md 4.12): its principal, which names it in the refusal; "" = not sandboxed. Such
  // a program names no '/'-global, and of the '#' channels, which are never scoped, only those
  // `own_hash` accepts (its own tick, an async call's reply). A channel future it waits on must be
  // one of those or under its own root. Every refusal is a PermissionError, whatever `enforce`
  // says.
  std::string sandbox;
  std::function<bool(const std::string &channel)> own_hash;
  /// The capacities and full policies its document declared (IO-1, channel_flow.h), by
  /// scheduler key (resolve_channel_key of the document's root and the declared name). The
  /// Runtime declares them at the document's home when it loads (Runtime::set_channel_flow); a
  /// msg-send, msg-close or msg-stats on such a key declares it too (scheduler_base::
  /// declare_channel), where its home was not known then.
  /// Empty for a document that declares none: its msg-* take today's path.
  std::vector<std::pair<std::string, channel_flow_policy>> flow;
};

// A per-DOCUMENT resource scope, threaded through intrinsics_context by a non-owning pointer. The
// HOST (e.g. the Ariadne Runtime) owns exactly ONE per live document and tears it down during
// document teardown — while the app and its state tree are still alive — so resources an intrinsic
// opens during the document's life (streams, handles, …) are destroyed deterministically WITH the
// document, not at process exit. This is the non-singleton alternative to a process-static owning
// table: ownership follows the owning object's lifetime, never a global. A context whose host
// installs no scope (e.g. the load-time init: lane) leaves `document` null; such an intrinsic must
// fail cleanly rather than leak a resource with no owner.
//
// Resources live in typed, named slots. slot<T>(key, args…) get-or-creates a T owned by the scope
// and returns a stable pointer to it; every call with the SAME key returns the SAME object (a key
// reused with a different T returns nullptr — a programming error, caught without RTTI via a
// per-type tag). On clear()/destruction the slots are destroyed in REVERSE creation order, each
// resource's destructor running while the owning document/app is still alive.
class document_scope {
public:
  document_scope() = default;
  ~document_scope() { clear(); }
  document_scope(const document_scope &) = delete;
  document_scope &operator=(const document_scope &) = delete;

  template <class T, class... Args> T *slot(const std::string &key, Args &&...args) {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = slots_.find(key);
    if (it != slots_.end())
      return std::strcmp(it->second.tag, type_tag<T>()) == 0
                 ? static_cast<T *>(it->second.obj.get())
                 : nullptr;
    auto obj = std::make_shared<T>(std::forward<Args>(args)...);
    T *raw = obj.get();
    slots_.emplace(key, entry{std::static_pointer_cast<void>(std::move(obj)), type_tag<T>()});
    order_.push_back(key);
    return raw;
  }

  // Destroy every slot now (reverse creation order), running each resource's destructor while the
  // owner is still alive. Idempotent; the destructor calls it. Resources are released OUTSIDE the
  // lock — a resource dtor may re-enter state/scheduler.
  void clear() {
    std::vector<std::shared_ptr<void>> victims;
    {
      std::lock_guard<std::mutex> lk(mu_);
      victims.reserve(order_.size());
      for (auto it = order_.rbegin(); it != order_.rend(); ++it) {
        auto s = slots_.find(*it);
        if (s != slots_.end())
          victims.push_back(std::move(s->second.obj));
      }
      slots_.clear();
      order_.clear();
    }
  } // victims' destructors run here, after the lock is released

  /// Stage 3 (S3-Q4; td 4.15 step 3): whether a spawn-isolated child, which runs in a spawn group
  /// on another thread, may use this scope. Its host declares it (set_shared_across_threads) only
  /// when every resource it holds or will hold is safe to use from any thread. False (the default):
  /// the child's context gets no document, and verbs that need one fail cleanly, as an init
  /// lane's do.
  bool shared_across_threads() const noexcept { return shared_across_threads_; }
  /// The host thread, before any spawn-isolated child is placed.
  void set_shared_across_threads(bool shared) noexcept { shared_across_threads_ = shared; }

private:
  // An RTTI-free type identity that is STABLE ACROSS MODULE BOUNDARIES. The compiler's
  // function-signature macro embeds T's name, so the same T yields a byte-identical string in every
  // translation unit — including ones compiled into different shared libraries. We compare tags by
  // CONTENT (std::strcmp in slot()), so the per-module address of the string is irrelevant. The old
  // tag — the address of a function-local `static` — was NOT stable: Windows does not merge such
  // statics across DLLs (libcvc.dll vs cvcGL.dll), so a slot created in one module read as a
  // mismatch (nullptr) in another, e.g. a gl-bind-stream sink published and read across the seam.
  // Distinct types still have distinct signatures, so a key reused with a different T is caught.
  template <class T> static const char *type_tag() {
#if defined(_MSC_VER)
    return __FUNCSIG__;
#else
    return __PRETTY_FUNCTION__;
#endif
  }
  struct entry {
    std::shared_ptr<void> obj;
    const char *tag;
  };
  std::mutex mu_;
  std::vector<std::string> order_; // creation order, for LIFO teardown
  std::unordered_map<std::string, entry> slots_;
  bool shared_across_threads_ = false; // Stage 3: set by the host thread before any spawn
};

struct intrinsics_context;

/// A spawned child's environment and the context its intrinsics use, which the child's process
/// keeps alive (td 4.15).
struct spawn_setup {
  environment_ptr env;
  std::shared_ptr<void> context;
  /// Called with the child's pid once it is submitted: a host that reaps its finished children
  /// (their processes keep `context` alive) records them here. Optional.
  std::function<void(int pid)> spawned;
  /// Stage 3 (S3-Q5): the spawn context's promise that the child may move between groups when a
  /// spawn set places it (spawn-isolated): `context` holds the child's intrinsics_context, whose
  /// natives read sched, host and tracker from it per call, and nothing else the child can reach
  /// captures a scheduler, a host or a group. make_spawn_context sets it only over its own frozen
  /// default base with no after_register, or when the host passes spawn_flags{movable}. Ignored by
  /// a plain spawn and by spawn-isolated's fallback (the child then never moves).
  bool movable = false;
  /// The intrinsics_context `context` holds, or null: the restore verb pins a restored process's
  /// watches at its root and records them in its registry (restore_env::context). Optional.
  intrinsics_context *intrinsics = nullptr;
};

/// Stage 3 (S3-Q5): what a host promises of the children of a make_spawn_context it builds.
struct spawn_flags {
  /// The children are movable (spawn_setup::movable): the host's after_register binds nothing
  /// that captures a scheduler, a host or a group, and its base holds nothing mutable.
  bool movable = false;
};

struct intrinsics_context {
  scheduler_base *sched = nullptr;   // Non-owning; outlives context (sync or async scheduler)
  cvc::state *root = nullptr;        // Non-owning; app-scoped lifetime
  memory_tracker *tracker = nullptr; // Non-owning; scheduler member
  std::shared_ptr<process> proc;     // Shared with scheduler
  int pid = -1;                      // Current process PID
  std::string uid;                   // Process user identity
  std::string cluster_id;            // Cluster identity
  std::string node_id;               // Node identity
  std::string root_path;             // Chroot path (empty = full tree)
  /// Owning pins of `root` and its ancestors (td 4.8): every node from the tree's root node down
  /// to `root` inclusive, so back() == root. Empty until first pinned (pinned_root), then never
  /// empty; an unchrooted context holds just the root. Copied to spawned children. Released leaf
  /// first (pin_vector): a context can outlive the document it is chrooted in.
  cvc::pin_vector root_pins;
  /// The chain pins an intrinsic call of this context holds to its end (intrinsics.cpp), kept
  /// between calls and popped back to where each call found them: empty between calls, so a call
  /// allocates nothing once it has grown. Not copied to spawned children.
  std::vector<cvc::state::state_ptr> pin_scratch;
  const channel_policy *channels = nullptr; // §12 channel enforcement (non-owning; host-installed)
  document_scope *document = nullptr; // Per-document resource owner (non-owning; host-installed)

  // State-watch connection registry (opaque — managed by intrinsics impl)
  struct watch_entry {
    std::string path;
    value_t handler;
    std::function<void()> disconnect; // Disconnects from boost signal
  };
  std::unordered_map<int, watch_entry> watches;

  // with-lock (docs/STATE_EXEC_LOCKS.md 5.5): the timeout of a request that names none (nullopt:
  // wait as long as it takes), and whether a lock wait is allowed at all (false: every busy
  // request is as :timeout 0, as Ariadne's init lane wants).
  std::optional<double> lock_default_timeout;
  bool lock_wait_allowed = true;

  /// How a child spawned from this context is set up (td 4.15): its environment and context. Unset:
  /// the child gets the bare builtins, as before.
  std::function<spawn_setup(const intrinsics_context &parent)> spawn_context;

  /// Called with the pid of each child the running program forks, once it exists. A forked child
  /// shares this context (its natives point at it), so a host that frees the context when its
  /// process ends (Ariadne's actions) keeps it while the children live. Unset: nothing is called.
  std::function<void(int pid)> on_child;

  /// The async host of the context's group (td 4.9, B30), non-owning: providers register their
  /// async functions on it and post their completions to its parking_scheduler(). Null: the host
  /// set none.
  async_host *host = nullptr;
};
static_assert(std::is_aggregate_v<intrinsics_context>); // hosts may brace-initialise it

/// Register all DSL intrinsics into an environment.
///
/// The context pointer must remain valid for the lifetime of any evaluation
/// that uses the returned environment.  Typically, the scheduler creates one
/// context per process and injects intrinsics before execution begins.
void register_intrinsics(environment_ptr env, intrinsics_context *ctx);

/// The verbs that start a child process: spawn, spawn-opts, fork, restore, spawn-isolated and
/// spawn-isolated-opts. A host that confines who starts children (a sandbox's process cap and its
/// refusal of an isolated child, has?'s answers, a guest that may not start programs) takes the
/// names from here, so a new spawn verb can't be missed. A constant table: no process-wide state
/// (tools/singleton_scan).
std::span<const std::string_view> spawn_verbs() noexcept;
/// Whether `name` is one of spawn_verbs().
bool is_spawn_verb(std::string_view name) noexcept;
/// Whether `name` is a spawn verb whose child runs in another group (spawn-isolated,
/// spawn-isolated-opts), which a sandbox refuses.
bool is_isolated_spawn_verb(std::string_view name) noexcept;

/// The spawn_context callback for a host that registers the plain intrinsics: each child gets a
/// context copying the parent's (scheduler, async host, root, chroot, identity, channel policy,
/// document, lock fields and this callback, so grandchildren get one too) and
/// `environment::extend(base)` with the intrinsics registered over it, then `after_register` (the
/// host's own bindings). A null `base` is one default environment, made with the callback and
/// shared by its children.
///
/// Stage 3 (S3-Q4, S3-Q5): the default base it makes is frozen once built (only its construction
/// writes it, and freezing changes set and set_existing, not lookups), and its children are
/// movable (spawn_setup::movable) when it makes its own base and is given no after_register. The
/// child's sched is the parent's resolved() scheduler (scheduler_base::resolved), never a movable
/// parent's forwarder.
std::function<spawn_setup(const intrinsics_context &)> make_spawn_context(
    environment_ptr base = nullptr,
    std::function<void(const environment_ptr &, intrinsics_context &)> after_register = {});
/// The same, with the host's promise: the children are movable when `flags.movable` (the host's
/// own promise for its base and its after_register, S3-Q5), whatever the base and hook.
std::function<spawn_setup(const intrinsics_context &)> make_spawn_context(
    environment_ptr base,
    std::function<void(const environment_ptr &, intrinsics_context &)> after_register,
    spawn_flags flags);

/// Resolve `root_path` against `tree_root` and apply chroot to `ctx`.
///
/// If `root_path` is non-empty, sets ctx->root to the subtree node at
/// that path (creating it if needed) and records ctx->root_path.
/// If `root_path` is empty, ctx->root stays at `tree_root`.
///
/// Call this after assigning ctx->root = &tree_root and before
/// register_intrinsics().
void apply_chroot(intrinsics_context &ctx, cvc::state &tree_root, const std::string &root_path);

/// `ctx->root`, with root_pins holding it and its ancestors (td 4.8). When root_pins is empty or
/// its back() is not `root` (a host assigned `root` directly), it pins `root` and its parents
/// first, as the host promises the node is alive when it assigns it. Call on the context's
/// scheduler thread.
cvc::state &pinned_root(intrinsics_context *ctx);

/// §12 channel scoping: the message-channel key for `channel` under chroot `root_path`, mirroring
/// how state paths are chrooted. This is the PURE-STRING form (no state-tree walk, so it is
/// thread-safe) for HOST posters that must post to the same key a scoped `(msg-recv …)` resolves —
/// e.g. a compute-pool worker calling post_message(resolve_channel_key(root_path, "nav.done"), …),
/// where root_path comes from the action's intrinsics_context.root_path. Post to the scheduler the
/// program parks on: `ctx->host->parking_scheduler()`, read in the intrinsic (an isolated
/// document's group), or the app's exec_scheduler() when that is null. A post to exec_scheduler()
/// on a channel of a program in another group (an isolated document's, under its prefix) is passed
/// on to that group, the channel's home, by the app's router (S2b), one hop more than a post to the
/// parking scheduler; a '#' key is never passed on, so such a post on one stays in group 0's queue
/// and never wakes the program. An isolated document's group lives while the document stays in it:
/// a move or teardown destroys it once its host's own calls have ended, which do not include a
/// compute_async job, so such a job must end before the document moves or goes (an async function
/// on `*ctx->host` needs no such care).
/// Rules (identical to the intrinsic-side resolver, minus grant-link following which needs the
/// tree): a '#'-bearing channel (the runtime's own tick/key/pointer channels) and an empty
/// root_path return `channel` verbatim (backward-compatible); a leading '/' is an app-root-global
/// escape (returned with the '/' stripped); otherwise the channel is private to the document at
/// "<root_path>.channels.<name>". A host that needs to post to a link-GRANTED channel must resolve
/// on the scheduler thread (the intrinsic path does that) and capture the string — never walk the
/// tree off-thread.
std::string resolve_channel_key(const std::string &root_path, const std::string &channel);

/// The sandbox's check (channel_policy::sandbox) of a channel a program names to `verb`: `channel`
/// as msg-* takes it, or, `resolved`, the scheduler key a channel future carries. Throws a
/// PermissionError naming the channel and the principal when the sandbox does not allow it; a no-op
/// for a context with no sandboxed policy.
void enforce_sandbox_channel(const intrinsics_context *ctx, const std::string &channel,
                             bool resolved, const char *verb);

/// IO-1b: why a document with the channel policy `policy` may not name `channel` (as its programs
/// name a channel) in a `channels:` entry's tee:. The checks a program's msg-send makes of the
/// channel it names (enforce_sandbox_channel, enforce_channel_policy), with the declaration
/// required whatever `policy.enforce` says: a copy target is a declared channel, or as "/name" a
/// declared global, and never another scope's. "" when it may.
std::string copy_target_refusal(const channel_policy &policy, const std::string &channel);

// §13.8 async park primitive — suspend the CURRENTLY-RUNNING process until a value is delivered on
// scheduler channel `ch`, returning a nil placeholder that the scheduler's delivery
// (deliver_to_receivers) patches with the real value in the ENCLOSING expression. This is the
// msg-recv protocol, factored so `await` and host async verbs (e.g. an (http-get) that self-parks)
// share ONE audited suspend path — no evaluator change needed. `ch` must be an ALREADY-RESOLVED
// scheduler key (the caller applies channel policy/scoping; a '#'-runtime channel is exempt). The
// running process is named by `proc` + `pid` (from sched->current_process()/current_pid(), with the
// ctx->proc / ctx->pid fallback for unit-test contexts). Fast-paths a buffered inbox / pending so a
// value that beat the park is returned without suspending. THROWS if the process cannot be
// suspended, or if this is a top-level call with no enclosing frame to receive the delivered value
// (which would otherwise leave a done-and-waiting zombie).
value_t park_on_channel(scheduler_base *sched, process *proc, int pid, const std::string &ch);
/// The same for `verb`'s receive (msg-recv's): once nothing is queued, a channel that was closed
/// (IO-1, channel_flow.h) gives nil after a `done` close, and after any other code raises
/// RuntimeError "<verb>: <code>: <reason>" with `code` and `reason`, instead of parking.
value_t park_on_channel(scheduler_base *sched, process *proc, int pid, const std::string &ch,
                        const char *verb);

// §13.8 futures — a future handle is a tagged one-key dict {"__future__": "<reply-channel>"} (a
// dict_ptr; NO new value_t alternative, so no codec/serialization ripple). An async producer such
// as (http-get-async) returns make_future(chan); (await <future>) and (msg-recv <future>) unwrap it
// with future_channel_of and park on the channel, while a plain value / non-future dict yields
// nullopt (treated as an already-settled value). make_future + future_channel_of are the single
// shared convention so producers and consumers never disagree on the tag.
value_t make_future(const std::string &channel);
std::optional<std::string> future_channel_of(const value_t &v);

// IO-2 (stdio_binding.h; docs/roadmap/ARIADNE_STDIO.md 5.1, 5.2): the process's stdin, stdout and
// stderr. register_intrinsics binds print, eprint, read-line, (stdio), spawn-opts and
// spawn-isolated-opts.

/// The binding as (stdio) gives it: {stdin stdout stderr}, each its key, "null", or nil for a
/// name that keeps today's path. Nil for every name when `b` is null.
value_t stdio_dict(const stdio_ptr &b);

/// A child's binding from spawn-opts' "stdio" dict `opt`, over `parent` (the caller's). Each
/// name takes "inherit" (the default: the caller's slot), "null", or a channel the caller could
/// use that way: a name msg-send (stdout, stderr) or msg-recv (stdin) would accept from the
/// caller, checked as they check it (its scope, its grants, the sandbox and a strict channel
/// policy; no '#' name), or a key of the caller's own binding of the same direction, so (stdio)
/// passed back works and widens nothing (S2). A stdio name passes the caller's slot of that name,
/// for a slot of the same direction. Anything else raises ValueError or PermissionError. Null
/// when every slot keeps today's path.
stdio_ptr parse_spawn_stdio(intrinsics_context *ctx, const value_t &opt, const stdio_ptr &parent,
                            const char *who);

/// The slot for `n` on the channel `name` of `ctx`'s scope, checked as a program of it is that
/// sends on it (stdout, stderr) or receives (stdin): its grants, the sandbox and a strict channel
/// policy; no '#' name. `where` starts the message of a refusal, `who` names the verb or the key
/// that asked. Raises ValueError or PermissionError. parse_spawn_stdio's, and what a document's
/// `stdio: {stdout: {to: ch}}` binds (IO-4).
stdio_slot stdio_channel_slot(intrinsics_context *ctx, const std::string &name, stdio_name n,
                              const std::string &where, const char *who);

/// A `print` (stdio_name::out) or `eprint` (err) native for a host that binds its own print by
/// name over register_intrinsics' (Ariadne's capture): for a process whose slot is bound it sends
/// the line there, as register_intrinsics' does; for one whose slot keeps today's path it hands
/// the line to `unbound`.
native_fn make_stdio_print(intrinsics_context *ctx, stdio_name which, print_sink unbound);

namespace detail {
/// The shortest text that reads back as `d`, in std::to_chars(char*, char*, double)'s exact form:
/// the shortest round-trip digits (the closest such string when two have the same length), written
/// fixed or scientific (`e`, a sign, at least two exponent digits), whichever is shorter, fixed on
/// a tie. format_number_shortest (types.h) uses std::to_chars where the library has it; libc++
/// builds without floating to_chars (older macOS targets, Emscripten) use this, so a node's text
/// and a printed float are the same on every platform. Built everywhere, so every platform's tests
/// check it against to_chars.
std::string format_number_shortest_fallback(double d);
} // namespace detail

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_INTRINSICS_H

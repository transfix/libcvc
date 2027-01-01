/**
 * @file stdio_binding.h
 * @brief A process's stdin, stdout and stderr (IO-2, docs/roadmap/ARIADNE_STDIO.md 5.1, 5.2).
 *
 * Each process may carry a binding for its three names. A null binding (the default, and every
 * host-made process until a host installs an edge) is today's path exactly (R7): `print` writes
 * to stdout (print_to_stdout), `eprint` to stderr, `read-line` gives nil, and the names
 * `stdin`, `stdout` and `stderr` are ordinary channel names under the process's root.
 *
 * A slot of a binding is one of:
 *
 * - **host**: that name keeps today's path (an unbound name);
 * - **channel**: a scheduler key, already resolved. `print` sends its line there as one
 *   text/plain message, `eprint` sends to stderr's, `read-line` receives on stdin's, and
 *   `(msg-send "stdout" ...)` and the other msg verbs resolve the name to the key before the
 *   chroot rule;
 * - **null**: a send is a no-op that returns {status "delivered"}, a receive gives nil at once
 *   (stdin's end), msg-pending gives 0 and msg-close #f.
 *
 * A channel slot the host made for its edge is `host_owned`: the first use of that slot declares
 * design 6.4's default policy on its key (stdin and stdout `wait`, 64 KiB; stderr `drop`,
 * 64 KiB), so a program that never touches stdio keeps IO-1's undeclared path (R8). A slot
 * redirected to a document's own channel (spawn-opts) is not: that key keeps the document's
 * declared policy, or the undeclared rule.
 *
 * Direction (5.3 item 3): through a bound name, stdout and stderr are send-only and stdin is
 * receive-only. msg-recv and msg-pending refuse a bound stdout or stderr, and msg-send a bound
 * stdin, with PermissionError. msg-close and msg-stats take all three.
 *
 * spawn, spawn-isolated, fork and restore copy the caller's; spawn-opts and spawn-isolated-opts
 * override it per name (parse_spawn_stdio). A process with a binding is refused by a move until
 * IO-1's codec part carries it (IO-Q6 (b)).
 */
#ifndef CVC_STATE_EXEC_STDIO_BINDING_H
#define CVC_STATE_EXEC_STDIO_BINDING_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace cvc::state_exec {

/// The three names.
enum class stdio_name : std::uint8_t { in, out, err };

/// "stdin", "stdout" or "stderr".
const char *to_string(stdio_name n) noexcept;

/// The name `s` is, or false: compares the length first, so other names pay almost nothing.
bool parse_stdio_name(std::string_view s, stdio_name &out) noexcept;
inline bool is_stdio_name(std::string_view s) noexcept {
  stdio_name n;
  return parse_stdio_name(s, n);
}

/// One name's slot.
struct stdio_slot {
  enum class kind : std::uint8_t { host, channel, null };
  kind k = kind::host;
  /// The scheduler key, for a channel slot.
  std::string key;
  /// The host made this key for its edge: its first use declares 6.4's default policy. On a null
  /// slot, that its host has no stdin to give.
  bool host_owned = false;
  /// The host's slot this one was taken from, where that isn't its own name's: a child's stdout
  /// that is its parent's stderr (spawn-opts). Unset for a name's own.
  std::optional<stdio_name> taken_from;
  /// The key came through a read-only grant (mode: ro): it may be received on, never closed,
  /// as the grantee itself may not close it (IO-1). Only a stdin slot can be one.
  bool read_only = false;
  /// The key is its giver's, handed on for use alone (IO-4): a channel granted send-only
  /// (mode: send), or what a document passes a module it loads (`stdio:`). It may not be closed
  /// through this slot, which would end the giver's own stream.
  bool granted = false;

  static stdio_slot host() { return {}; }
  static stdio_slot null(bool host_owned = false) {
    return {kind::null, {}, host_owned, std::nullopt, false, false};
  }
  static stdio_slot channel(std::string key, bool host_owned = false, bool read_only = false,
                            bool granted = false) {
    return {kind::channel, std::move(key), host_owned, std::nullopt, read_only, granted};
  }
  bool bound() const noexcept { return k != kind::host; }
  /// Whether it is as its host made it: the host's own, for its own name.
  bool as_hosts() const noexcept { return host_owned && !taken_from; }
  friend bool operator==(const stdio_slot &a, const stdio_slot &b) {
    return a.k == b.k && a.key == b.key && a.host_owned == b.host_owned &&
           a.taken_from == b.taken_from && a.read_only == b.read_only && a.granted == b.granted;
  }
};

/// A process's three slots. Shared, never changed once made (a process holds a pointer to a
/// const one), except for the flags that record a host-owned slot's first use.
struct stdio_binding {
  stdio_slot in, out, err;
  /// The host gives every process of one chroot this binding (IO-4, a module's as its loader's
  /// `stdio:` has it): whatever its slots are, a process the restore verb makes there gets it
  /// again, so the snapshot verb takes one that has it. False for one a program made (spawn-opts).
  bool host_made = false;

  stdio_binding() = default;
  stdio_binding(stdio_slot i, stdio_slot o, stdio_slot e, bool made_by_host = false)
      : in(std::move(i)), out(std::move(o)), err(std::move(e)), host_made(made_by_host) {}
  stdio_binding(const stdio_binding &o)
      : in(o.in), out(o.out), err(o.err), host_made(o.host_made) {}
  stdio_binding &operator=(const stdio_binding &) = delete;

  const stdio_slot &operator[](stdio_name n) const noexcept {
    return n == stdio_name::in ? in : n == stdio_name::out ? out : err;
  }
  /// Whether any slot is bound (a channel or null).
  bool any_bound() const noexcept { return in.bound() || out.bound() || err.bound(); }
  /// Whether every bound slot is the host's own: a key it made for its edge, or a stdin at its end
  /// (null), whoever left it so. Not one a program gave (spawn-opts), the host's other output
  /// among them, nor an output it threw away. Nor one handed on from another chroot (granted): a
  /// process that leaves this one loses it.
  bool host_edge() const noexcept {
    const auto hosts = [](const stdio_slot &s) {
      return !s.bound() || (s.k == stdio_slot::kind::channel && s.as_hosts() && !s.granted);
    };
    return (in.k == stdio_slot::kind::null || hosts(in)) && hosts(out) && hosts(err);
  }

  /// Whether `n`'s slot has been used since this binding was made (a host-owned slot's policy
  /// declared). Any thread may read it: an edge asks it to start its stdin reader lazily.
  bool used(stdio_name n) const noexcept {
    return (used_.load(std::memory_order_acquire) & bit(n)) != 0;
  }
  /// Record `n`'s first use; true when this call was the first.
  bool mark_used(stdio_name n) const noexcept {
    return (used_.fetch_or(bit(n), std::memory_order_acq_rel) & bit(n)) == 0;
  }

private:
  static constexpr std::uint8_t bit(stdio_name n) noexcept {
    return static_cast<std::uint8_t>(1u << static_cast<unsigned>(n));
  }
  mutable std::atomic<std::uint8_t> used_{0};
};

/// What a process holds: null for "all host" (today's path).
using stdio_ptr = std::shared_ptr<const stdio_binding>;

/// Design 6.4's default capacity for the three stdio keys an edge owns.
inline constexpr std::size_t kStdioCapacityBytes = std::size_t{64} * 1024;

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STDIO_BINDING_H

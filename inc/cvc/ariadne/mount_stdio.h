/**
 * @file mount_stdio.h
 * @brief What a document gives a module it loads for its stdin, stdout and stderr: `stdio:` on
 *        `load:` and `mounts:` (IO-4, docs/roadmap/ARIADNE_STDIO.md 5.5; docs/ARIADNE.md 9.9).
 *
 * The value of each name is stdio_spec.h's. A name that is not given is `own`. The Runtime makes
 * the module's binding of them when its first program starts (Runtime::Impl::stdio_for).
 */
#ifndef CVC_ARIADNE_MOUNT_STDIO_H
#define CVC_ARIADNE_MOUNT_STDIO_H

#include <cvc/state/state_exec/stdio_spec.h>
#include <optional>

namespace cvc {
namespace ariadne {

/// A mount's `stdio:` (WidgetNode::stdio, MountsSpec::stdio, MountRequest::stdio).
struct MountStdio {
  std::optional<cvc::state_exec::stdio_spec> in, out, err;

  std::optional<cvc::state_exec::stdio_spec> &at(cvc::state_exec::stdio_name n) noexcept {
    return n == cvc::state_exec::stdio_name::in    ? in
           : n == cvc::state_exec::stdio_name::out ? out
                                                   : err;
  }
  const std::optional<cvc::state_exec::stdio_spec> &
  at(cvc::state_exec::stdio_name n) const noexcept {
    return const_cast<MountStdio *>(this)->at(n);
  }
  bool empty() const noexcept { return !in && !out && !err; }
  /// Whether `n` is anything but the module's own.
  bool gives(cvc::state_exec::stdio_name n) const noexcept {
    const std::optional<cvc::state_exec::stdio_spec> &v = at(n);
    return v && (v->primary.k != cvc::state_exec::stdio_target::kind::own || !v->copies.empty());
  }
  bool gives_any() const noexcept {
    using cvc::state_exec::stdio_name;
    return gives(stdio_name::in) || gives(stdio_name::out) || gives(stdio_name::err);
  }
  /// Whether it passes on the stdin of the document that loads it: what delegate.stdin is for.
  bool passes_stdin() const noexcept {
    return in && in->primary.k == cvc::state_exec::stdio_target::kind::inherit;
  }
  friend bool operator==(const MountStdio &, const MountStdio &) = default;
};

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_MOUNT_STDIO_H

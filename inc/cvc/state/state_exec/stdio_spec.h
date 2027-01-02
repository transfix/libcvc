/**
 * @file stdio_spec.h
 * @brief Where one of a program's stdin, stdout and stderr goes, as its starter writes it (IO-4,
 * docs/roadmap/ARIADNE_STDIO.md 5.5).
 *
 * One grammar for every place that gives a program its stdio: a document's `stdio:` key on `load:`
 * and `mounts:`, and the `stdio` option of a verb that starts a host process. Each name (stdin,
 * stdout, stderr) takes one value:
 *
 * | Value | It is |
 * |---|---|
 * | `"inherit"` | the starter's own stream of that name |
 * | `"own"` | the started program's own, which the starter does not share |
 * | `"null"` | nothing: output is thrown away, input is at its end |
 * | `{to: ch}` | the starter's channel `ch` |
 * | `{tee: [v, c, ...]}` | `v`, and a copy of each message to every `c` (stdout and stderr only) |
 *
 * What `own` and a missing name mean in detail is the caller's. This reads the value only: whether
 * the starter may use `ch` that way, and whether the program may have the starter's stdin, are
 * checked where it is bound.
 */
#ifndef CVC_STATE_EXEC_STDIO_SPEC_H
#define CVC_STATE_EXEC_STDIO_SPEC_H

#include <cstdint>
#include <cvc/state/state_exec/stdio_binding.h>
#include <cvc/state/state_exec/types.h>
#include <string>
#include <vector>

namespace cvc::state_exec {

/// One place a stream goes to (or comes from).
struct stdio_target {
  enum class kind : std::uint8_t { inherit, own, null, to };
  kind k = kind::own;
  /// The channel's name as it was written, for `to`: not resolved, not checked.
  std::string channel;
  friend bool operator==(const stdio_target &, const stdio_target &) = default;
};

/// One name's value.
struct stdio_spec {
  stdio_target primary;
  /// A tee's copies (IO-Q9): at most kMaxChannelCopies, each `inherit` or `to`, none of them the
  /// primary or named twice. Empty for stdin.
  std::vector<stdio_target> copies;
  friend bool operator==(const stdio_spec &, const stdio_spec &) = default;
};

/// "inherit", "own", "null" or "{to: ch}".
std::string to_string(const stdio_target &t);

/// Read `v` as `n`'s value. False, with `why` a sentence that starts with the name ("stdout takes
/// ..."), for anything else; `out` is then as it was. A nil is refused: a reader whose null is not
/// a string (YAML's) passes "null" for it.
bool parse_stdio_spec(stdio_name n, const value_t &v, stdio_spec &out, std::string &why);

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_STDIO_SPEC_H

/**
 * @file builtins.h
 * @brief Built-in operator registry for the state_exec DSL.
 *
 * Provides make_builtins() which returns an environment containing all
 * core DSL operators: arithmetic, comparison, logic, string, list, dict,
 * OOP (class/new/method-call), higher-order (map/filter/reduce/apply),
 * and control flow (if/cond/begin/let/define/set!/lambda/defmacro).
 */
#ifndef CVC_STATE_EXEC_BUILTINS_H
#define CVC_STATE_EXEC_BUILTINS_H

#include <cvc/state/state_exec/types.h>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace cvc {
class app;
} // namespace cvc

namespace cvc::state_exec {

/// Registry of built-in functions.
///
/// All operators from the DSL (arithmetic, comparison, string, list, dict,
/// OOP, higher-order) are registered here as native_fn values.  The registry
/// is returned as an environment_ptr that can be used as the global scope
/// for any evaluator variant.
class builtins {
public:
  /// Create the default built-in registry with all standard operators. Each call builds a new
  /// one, its outer a new frozen stdlib scope (stdlib_registry::make_scope()): nothing in it is
  /// shared with another environment or app.
  static environment_ptr make_default_environment();

  /// Register a single built-in function by name.
  static void register_fn(environment_ptr env, const std::string &name, native_fn fn);

  /// Mark the native `env` binds to `name` as taking state paths at `paths` (path_native: bit i
  /// for argument i, kLastPathArg for the last), binding the marked one in `env`. Nothing when
  /// `name` isn't bound to a native, or `paths` is 0.
  static void mark_path_args(environment_ptr env, const std::string &name, std::uint32_t paths);
};

/// The path `arg` names as written, for a static check of a program (a lint): a string as it is,
/// and `@a.b` or `(ref seg ...)` whose segments are all strings or integers, joined. Otherwise
/// (a variable, a call, a computed segment) nothing.
std::optional<std::string> literal_state_path(const value_t &arg);

/// A lambda's or defun's parameter list (`params`, the form's first list) read into `cls`'s
/// params, variadic and path_params (docs/ARIADNE_SPEC.md 11.2): each a symbol, `&rest`, or
/// `@name`, read as `(ref "name")`, a parameter that takes a state path. `form` names the form
/// in a TypeError: a parameter that is none of these, an `@name` whose name is not one symbol
/// (`@a.b`, `@42`), `@` past the 31st parameter, or `@` with `&rest`.
void read_closure_params(const value_t &params, const char *form, closure &cls);

/// The arguments `callee` takes as state paths, as path_native::paths (is_path_arg reads it): a
/// marked native's, or a closure's `@name` parameters; else 0. `@a.b` or `(ref seg ...)`
/// written directly in such an argument passes the path.
std::uint32_t callee_path_args(const value_t &callee) noexcept;

/// A call's arguments checked against `cls`'s `@name` parameters before they are bound: a
/// non-string there is a TypeError naming the parameter.
void check_path_params(const closure &cls, std::span<const value_t> args);

/// The channels each of `programs` names statically, for a channel lint (docs/ARIADNE_SPEC.md
/// 12), in source order, one list a program: the first argument of each `msg-send`, `msg-recv`,
/// `msg-pending`, `msg-close` and `msg-stats` call, and each argument a call passes to a defun's
/// `@name` parameter that its body uses as a channel (a msg-* verb's first argument, or another
/// such parameter), when literal_state_path reads it. A defun in any of `programs` counts.
std::vector<std::vector<std::string>> static_channel_refs(std::span<const value_t> programs);

/// Every top-level form of the s-expression program `text`, as one list of them: the value a
/// static walk takes for a program (static_channel_refs, path_param_warnings), so a call in its
/// second form counts as one in its first does. Throws as parse_all does.
value_t parse_program(const std::string &text);

/// Warnings for a likely slip with `@name` parameters (docs/ARIADNE_SPEC.md 11.2): a defun's or
/// lambda's body that writes `@in` or `@in.x`, where `in` is one of its own `@` parameters, names
/// the node "in" or "in.x", not the path the caller passed. Each warning names the function and
/// what to write instead (`in`, `@{in}`, `@{in}.x`), once per function and spelling, in source
/// order. A nested lambda's or defun's own parameter list is not its body.
std::vector<std::string> path_param_warnings(std::span<const value_t> programs);

/// `app`'s frozen default environment: built at the first call for the app, then frozen, so the
/// app's groups on any thread share it (docs/STATE_EXEC_THREADED.md 4.2). A group's global env is
/// environment::extend() of it, so a set lands in the group's own scope: set() on this one
/// throws. Its outer is a stdlib scope of its own. One per app, destroyed with it: two apps never
/// share one. Bare schedulers, the app's and a plain pycvc Exec keep their own
/// make_default_environment().
environment_ptr frozen_builtins(cvc::app &app);

// --- Individual built-in implementations (for direct use / testing) ---

/// @name Arithmetic
/// @{
value_t builtin_add(std::span<const value_t> args);
value_t builtin_sub(std::span<const value_t> args);
value_t builtin_mul(std::span<const value_t> args);
value_t builtin_div(std::span<const value_t> args);
value_t builtin_mod(std::span<const value_t> args);
/// @}

/// @name Comparison
/// @{
value_t builtin_lt(std::span<const value_t> args);
value_t builtin_gt(std::span<const value_t> args);
value_t builtin_le(std::span<const value_t> args);
value_t builtin_ge(std::span<const value_t> args);
value_t builtin_eq(call_args args);
value_t builtin_ne(call_args args);
/// @}

/// @name String
/// @{
value_t builtin_str_concat(call_args args);
value_t builtin_str(call_args args);
value_t builtin_url_encode(std::span<const value_t> args); // (url-encode s) -> percent-encoded
value_t builtin_url_decode(std::span<const value_t> args); // (url-decode s) -> percent-decoded
/// @}

/// Percent-encode `s` per RFC 3986: the unreserved set (A-Za-z0-9 and -._~) passes through, every
/// other byte becomes %XX (uppercase hex; space -> %20). Shared by (url-encode) and Ariadne's HTTP
/// query/form builders so a query string and (url-encode) agree byte for byte.
std::string percent_encode(const std::string &s);
/// Reverse of percent_encode: %XX -> the byte (a malformed escape is kept literally); '+' -> space
/// (the application/x-www-form-urlencoded convention, so a decoded query value reads naturally).
std::string percent_decode(const std::string &s);

/// @name JSON (make_json_parse_job, make_json_encode_job in data_job.h)
/// @{
value_t builtin_json_parse(call_args args);  // (json-parse text) -> value
value_t builtin_json_encode(call_args args); // (json-encode v [indent]) -> text
/// @}

/// DSL text as code: one form as it is, several (or none) in a begin; a syntax error is a
/// ParseError with its `line` and `col`. The text is s-expressions, or clew with "clew"
/// (docs/CLEW.md). With eval, "evaluate this string" (make_parse_job in data_job.h).
value_t builtin_parse(call_args args); // (parse text [dialect]) -> code

/// Code as DSL text that parse reads back as it: s-expressions, or clew with "clew"; `width`
/// columns wide (96). A value with no text (a closure, a dict, a list that contains itself) is a
/// ValueError, and so is text past 1 MiB (print_source in printer.h).
value_t builtin_unparse(call_args args); // (unparse code [dialect [width]]) -> text

/// @name List
/// @{
value_t builtin_list(std::span<const value_t> args);
value_t builtin_car(std::span<const value_t> args);
value_t builtin_cdr(std::span<const value_t> args);
value_t builtin_cons(call_args args);
value_t builtin_nth(std::span<const value_t> args);
value_t builtin_set_nth(call_args args);
value_t builtin_length(std::span<const value_t> args);
value_t builtin_append(call_args args);
value_t builtin_slice(call_args args);
value_t builtin_del_nth(std::span<const value_t> args);
/// @}

/// @name Dict
/// @{
value_t builtin_dict(std::span<const value_t> args);
value_t builtin_get_attr(std::span<const value_t> args);
value_t builtin_set_attr(call_args args);
value_t builtin_del_attr(std::span<const value_t> args);
/// @}

/// @name OOP
/// @{
value_t builtin_send(call_args args);
/// @}

/// @name Higher-order
/// @{
value_t builtin_apply(call_args args);
/// @}

/// @name Type predicates
/// @{
value_t builtin_is_null(std::span<const value_t> args);
value_t builtin_is_list(std::span<const value_t> args);
value_t builtin_type_of(std::span<const value_t> args);
value_t builtin_isinstance(std::span<const value_t> args); // (isinstance x Class)
/// @}

/// @name Exceptions (docs/STATE_EXEC_EXCEPTIONS.md)
/// @{
value_t builtin_error(std::span<const value_t> args);  // (error message [data]): a RuntimeError
value_t builtin_assert(std::span<const value_t> args); // (assert cond [message [data]]): an
                                                       // AssertionError when cond is false
/// @}

/// @name Hashing and secure randomness
/// @{
value_t builtin_sha256(std::span<const value_t> args);     // (sha256 x): 32 bytes
value_t builtin_sha256_hex(std::span<const value_t> args); // (sha256-hex x): 64 lowercase hex
/// (random-token nbytes ["base64url"|"hex"]): nbytes (1..kRandomTokenMaxBytes) from the OS CSPRNG
value_t builtin_random_token(std::span<const value_t> args);
inline constexpr int64_t kRandomTokenMaxBytes = 256;
/// @}

/// @name I/O
/// @{
value_t builtin_print(call_args args);

/// Where a print line goes: the line, without its newline.
using print_sink = std::function<void(std::string line)>;

/// print's line from `args` (each as to_string prints it, a space between), handed to `sink`
/// once it is whole. A compound argument is printed by the concat data job, so a deep one is
/// sliced a node a step, and `sink` runs in the job's `then`. The call's value.
value_t print_line(call_args args, print_sink sink);

/// A `print` native that makes its line as builtin_print does (the same rendering, and the same
/// data job for a compound argument) and hands it to `sink` in place of stdout. A host binds it
/// over the builtin by name in a program's environment (builtins::register_fn) to take the
/// program's lines elsewhere: Ariadne's print capture, while a full-screen UI owns stdout.
native_fn make_print(print_sink sink);

/// builtin_print's writer: `line` and a newline to stdout, in one write holding stdout's lock.
/// When stdout is a terminal and `raw` is false, the line is escaped first (escape_controls), so a
/// program's text never drives the terminal (the ariadne-stdio design's S3). To a pipe or a file
/// it goes as it is.
void print_to_stdout(std::string line, bool raw = false);

/// (eprint x ...) with no binding (IO-2): print's line to stderr (print_to_stderr). A process
/// whose stderr is bound sends it there instead (the intrinsic, register_intrinsics).
value_t builtin_eprint(call_args args);

/// print_to_stdout for stderr: `line` and a newline in one write holding stderr's lock, escaped
/// when stderr is a terminal and `raw` is false.
void print_to_stderr(std::string line, bool raw = false);

/// Whether `fd` (0, 1 or 2) is a terminal. On Windows a console, not merely a character device:
/// `_isatty` is true for NUL too (design 6.5), so it asks GetFileType and GetConsoleMode. Asked
/// at each call: a host may redirect a stream while it runs.
bool fd_is_terminal(int fd);

/// `text` with each control character written as \xNN, two lowercase hex digits a byte: the C0
/// controls except tab and newline (and a carriage return just before a newline), DEL, the C1
/// controls (U+0080 to U+009F, both bytes of their UTF-8), and each byte that is not part of
/// well-formed UTF-8 (utf8::decode). Everything else is kept, printable text in any script
/// included, so ESC, BEL, CSI, OSC and DCS reach a terminal as text. A backslash is kept as it
/// is, so the result is for reading, not for reading back.
std::string escape_controls(std::string_view text);
/// @}

/// @name Logic
/// @{
value_t builtin_not(std::span<const value_t> args);
value_t builtin_and(std::span<const value_t> args);
value_t builtin_or(std::span<const value_t> args);
/// @}

} // namespace cvc::state_exec

#endif // CVC_STATE_EXEC_BUILTINS_H

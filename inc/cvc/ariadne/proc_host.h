#ifndef CVC_ARIADNE_PROC_HOST_H
#define CVC_ARIADNE_PROC_HOST_H

// Ariadne — a host letting its documents run OS programs (docs/roadmap/ARIADNE_STDIO.md 5.10,
// IO-9a and IO-9b; docs/ARIADNE.md §10.11).
//
// A document runs a program only when its host says which, as it reaches the network only when its
// host says where (net_host.h). ari, arigl, arisrv and cvc exec take, on their command line:
//   --proc-allow LINE       a program and the arguments it may take, one line of
//                           cvc/core/proc_policy.h ("git log --oneline -n {int}"); repeatable
//   --proc-policy FILE      FILE's allow, env and limit lines; repeatable
//   --proc-env NAME[=VALUE] programs also get NAME, from the host's environment or set to VALUE
//   --proc-allow-any        the outermost document may run any program, with any arguments
//   --proc-max-live N, --proc-timeout S, --proc-max-output BYTES, --proc-channel-capacity BYTES,
//   --proc-kill-grace S, --proc-rate N
//                           the limits (cvc::process::ProcLimits), over a policy file's lines
// Without --proc-allow, --proc-policy or --proc-allow-any, a document has no proc-* verbs and
// (has? "proc-run") is false. With them, enable_proc fixes each line's program to its absolute path
// and reads the environment programs get, once, and the outermost document gets
//
//   (proc-run PROGRAM ARGS [OPTS])
//   ;; (proc-run "git" (list "status" "--short") (dict "stdin" "" "timeout" 30))
//   ;; => {code 0 stdout "..." stderr "" truncated #f signal nil timed_out #f ms 41}
//
// as an async call: its program parks until the run ends, and the loop goes on meanwhile. ARGS is a
// list of strings. OPTS:
//   stdin    a string or bytes, written to the program and then closed (default: closed at once)
//   timeout  seconds, at most the host's (--proc-timeout); past it the program is stopped and the
//            reply says timed_out #t
//   env      a list of names: the program gets only those of the host's (below); a name the host
//            does not pass is an error
//   cwd      a folder under the host's working folder, relative, where the program starts
//   binary   #t: stdout and stderr are bytes; otherwise strings, with what is not UTF-8 replaced
// The reply's `code` is the exit code (nil when a signal ended it), `signal` the signal's name
// ("SIGKILL"; on Windows a program the host stopped), `truncated` whether stdout or stderr was cut
// at --proc-max-output, `ms` how long it ran.
//
// and, to use a program while it runs:
//
//   (proc-spawn PROGRAM ARGS [OPTS])
//   ;; (set p (proc-spawn "tool" (list "--watch") (dict "stdio" (dict "stderr" "null"))))
//   ;; => {handle "proc:3" stdin "proc.3.stdin" stdout "proc.3.stdout" stderr nil
//   ;;     exit "proc.3.exit"}
//   (proc-kill HANDLE)   ;; #t when it ran: it is being stopped. Its exit comes later, whether or
//                        ;; not anything reads its output; #f when it has ended
//
// proc-spawn's caller parks until the program runs (or raises RuntimeError: why it did not start).
// OPTS: env, cwd and binary as above, and
//   stdio    a dict of stdin, stdout and stderr, each
//            "own"           a new channel, named in the reply (the default)
//            "inherit"       the caller's own (ARIADNE_STDIO.md 5.1)
//            "null"          the null device: an end at once, or a drop
//            {to: CHANNEL}   a channel the caller may send on (receive on, for stdin)
//            {tee: [FIRST COPY ...]}   stdout and stderr: the first of these, and a copy of each
//                            message to the others (at most 8). A copy into a full `wait` channel
//                            holds the program up; any other drops what does not fit
// There is no timeout: a program runs until it ends, is stopped, or its caller's scope ends.
//
// Its channels are the document's, under `channels`, and made by the host: a program of the
// document sends on `stdin` with msg-send and closes it with msg-close, which is the program's end
// of input; it reads the others with msg-recv, whose message is msg-send's, its payload the text as
// it came (part of a line, or many; never part of a UTF-8 character) or bytes. Sending on one of
// those raises PermissionError. Each holds --proc-channel-capacity (64 KiB):
//   stdin, stdout  wait. A document that reads slowly makes the program wait in its write; one that
//                  sends faster than the program reads waits in its msg-send.
//   stderr         drops what it has no room for, and counts it (msg-stats). So waiting for `exit`
//                  without reading stderr never hangs. For every byte, {to: a `wait` channel}.
//   exit           gets one dict, {code 0 signal nil ms 41 stopped #f}, once every byte of stdout
//                  and stderr is in its channel. `code` is nil when a signal ended it, `signal` its
//                  name, `stopped` whether the host stopped it (proc-kill, its scope's end).
// A document that waits for `exit` and never reads stdout hangs, if the program writes more there
// than the channel and the pipe behind it hold: it waits in its write, and doesn't end. Read it to
// its end, give it "null", or stop the program. Once one has ended, by itself or by proc-kill, what
// its pipes still hold goes to its own channels past their capacity (at most 1 MiB each), and
// `exit` follows. Each closes once it is complete, so a msg-recv past the last message gives nil,
// however late. What ended programs left unread there is kept for a late reader, up to 16 MiB and
// 256 programs a document: past either, the oldest program's is released, and reads as ended. A
// channel given with {to:} or "inherit" is left open: others may use it. Its own policy holds: on
// a full `wait` one the last of an ended program's output waits for room, and its `exit` and its
// place among --proc-max-live wait with it, until proc-kill. Then it goes past the capacity too, or
// is dropped where an earlier one's did.
//
// A program belongs to the scope that started it, and is stopped with it: quitting an application,
// loading its text again (its load:s' programs with it, and an on_tick: of theirs that had one
// starts again; an application in a mounts: slot has a text of its own), closing its document, the
// host's end. While it runs, its caller's processes stay where they are
// (no group move, snapshot or move to another process), and `(ps)` names it in their `os` column.
// proc-spawn raises RuntimeError outside a document's own group: in a spawn-isolated child, or an
// action that runs in an action group (S3d).
//
// What is checked, before anything starts, in this order: ARGS is a list of at most 256 strings,
// 32 KiB in all, with no NUL (TypeError, ValueError); the program and ARGS match one of the host's
// lines (PermissionError, naming why not); each {path} argument resolves under the working folder
// (PermissionError); a stream goes to no channel that only the host writes, another program's
// output (PermissionError); on Windows, on a line that bounds its arguments, no argument holds a
// character that a program reading the ANSI code page gets as ASCII punctuation or a space
// (cvc::process::best_fit_ascii; PermissionError); the document has fewer than --proc-max-live
// programs running and started fewer than --proc-rate in the last minute (RuntimeError). Every
// refusal is an exception the document can catch.
//
// What a program gets: no shell; on Windows no batch file; its stdin, stdout and stderr and no
// other descriptor or handle; a group of its own that is stopped with it; and a clean environment:
// PATH, HOME, TMPDIR, LANG, LC_ALL and TZ on POSIX (PATH, PATHEXT, SystemRoot, SystemDrive, windir,
// TEMP, TMP, USERPROFILE and LANG on Windows), where the host has them, and the --proc-env names. A
// document never sets a value. When the program's caller is killed (kill, its scope's end, the
// host shutting down) the program is stopped: SIGTERM, then SIGKILL after --proc-kill-grace
// seconds; on Windows its job at once.
//
// --proc-allow-any (a command-line flag only, never a policy line) lets the outermost document run
// any program, a name looked up on the host's PATH at the call; everything else above still holds.
// It, and each `*` line, is a warning the host shows at start and again at exit (proc_warnings).
//
// Who gets the verbs: the outermost local document, in every host that takes the flags, with every
// line. A local document it loads gets them only by asking for proc.run in its requires: and
// being granted it (grants.h): then only the host's lines its grant covers, and never through
// --proc-allow-any. A sandboxed document gets none (its grant from the user is IO-9c), and
// neither do a relay's client programs. The registrations are the app's, as net_host's are.

#include <cstdint>
#include <cvc/core/proc_policy.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/types.h>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cvc {
class app;
namespace state_exec {
class document_scope;
struct intrinsics_context;
class scheduler_base;
} // namespace state_exec
namespace ariadne {

// What the host's flags asked for.
struct ProcHostConfig {
  std::vector<std::string> allow;        // --proc-allow LINE, in order
  std::vector<std::string> policy_files; // --proc-policy FILE, in order
  std::vector<std::string> env;          // --proc-env NAME or NAME=VALUE, in order
  bool allow_any = false;                // --proc-allow-any
  cvc::process::ProcLimitLines limits;   // the --proc-* limit flags that were given
  // Whether any flag turns programs on (the limit flags and --proc-env alone do not).
  bool enabled() const { return allow_any || !allow.empty() || !policy_files.empty(); }
};

// The --proc-* flags that take a value, and the one that takes none (--proc-allow-any).
inline constexpr const char *kProcValueFlags[] = {"--proc-allow",
                                                  "--proc-policy",
                                                  "--proc-env",
                                                  "--proc-max-live",
                                                  "--proc-timeout",
                                                  "--proc-max-output",
                                                  "--proc-channel-capacity",
                                                  "--proc-kill-grace",
                                                  "--proc-rate"};
inline constexpr const char *kProcAllowAnyFlag = "--proc-allow-any";

// One --proc-* flag of kProcValueFlags with its value, into `config`: "" or what is wrong with the
// value (a limit's number or size, read as a policy file's line reads it). A line or a file is
// only kept here; enable_proc reads it. A --proc-allow or --proc-env value is UTF-8: on Windows,
// where a host's argv is in the ANSI code page, a value that is one of the process's arguments is
// read from the same argument of the wide command line (split by the C runtime's rules), and is
// an error where two arguments read the same in the code page and differ wide.
std::string apply_proc_flag(ProcHostConfig &config, const std::string &flag,
                            const std::string &value);

// The flags' help lines, for a runtime's usage text.
std::string proc_flags_help();

// Turn programs on for documents run in `app`, as `config` says. Call once at setup, before
// load(); a config that is not enabled does nothing. Returns "" or what is wrong (a line whose
// program is not found or whose words do not parse, an unreadable or bad policy file, a bad
// environment name; on Windows, a process whose own arguments hold a --proc-* flag and whose C
// runtime read its command line differently from its wide form: U+3000 or U+FF02 splitting an
// argument, U+FF0D making a flag of one);
// nothing is turned on then. A second call replaces the first.
std::string enable_proc(cvc::app &app, const ProcHostConfig &config);

// Turn `app`'s off again: programs built afterwards get no proc-* verbs, and a call to one bound
// earlier raises. A proc-run in flight runs to its end; proc-spawn's programs are stopped.
void disable_proc(cvc::app &app);

// What enable_proc turned on, and what its documents have run.
struct ProcHostStatus {
  bool enabled = false;
  bool any = false;                            // --proc-allow-any
  std::vector<std::string> lines;              // each allow line, as written
  std::size_t unbounded = 0;                   // how many are `*` lines
  std::vector<std::string> unbounded_programs; // their programs, as written
  cvc::process::ProcLimits limits;             // in force: the flags over the policy files' lines
  std::uint64_t starts = 0;                    // programs started
  std::uint64_t unbounded_starts = 0;          // ... through a `*` line or --proc-allow-any
};
ProcHostStatus proc_host_status(cvc::app &app);

// The start warnings, one a line, for --proc-allow-any and each `*` line, in a local host's words
// (here `runtime` ari and `document` doc.ari):
//   ari: --proc-allow-any: doc.ari may run any program on this computer, with any arguments
//   ari: --proc-allow 'tool *': doc.ari may run tool with any arguments
// Empty when there is nothing to warn of.
std::vector<std::string> proc_warnings(const ProcHostStatus &status, const std::string &runtime,
                                       const std::string &document);

// What a start, an exit or a refusal was, for a host's log (arisrv's lines, a local host's log).
struct ProcEvent {
  enum class Kind { start, exit, refused };
  Kind kind = Kind::start;
  std::uint64_t n = 0;           // proc:<N>, from 1 (0 for a refusal)
  std::string program;           // as the document named it
  std::string path;              // the absolute path it ran ("" for a refusal)
  std::string scope;             // the calling program's scope
  std::string line;              // the line it matched ("*" for --proc-allow-any)
  bool unbounded = false;        // through a `*` line or --proc-allow-any
  std::vector<std::string> args; // its arguments (a host logs them only for an unbounded start)
  long long pid = 0;
  // exit: how it ended.
  long long code = -1;
  std::string signal;
  bool timed_out = false;
  double ms = 0;
  std::size_t out_bytes = 0, err_bytes = 0;
  std::string reason; // refused: why
};
// An event as one log line, without the host's prefix (SCOPING 5.10's forms, arisrv's included):
//   proc:<N> start <path> (<count> args) by <scope> pid <pid> via <line>
//   proc:<N> exit <code or signal> after <ms> ms (<bytes> out, <bytes> err[, timed out])
//   proc refused: <program> (<count> args) by <scope>: <reason>
// `with_args` adds an unbounded start's arguments, each escaped (a control character as \xNN) and
// cut at 256 bytes, the line at 4 KiB: arisrv's record of unchecked text. A local host never logs
// them, since they may hold the user's data.
std::string proc_event_line(const ProcEvent &event, bool with_args);

// Text from a document for one line of a host's log, escaped as proc_event_line escapes what it
// writes (each control character, line or paragraph separator, bidi control, '"' and byte that is
// not UTF-8 as \xNN, a backslash doubled), cut at `cap` bytes: arisrv's server-document warnings,
// which can carry text a client sent, so that none starts a line of its own.
std::string log_line_text(std::string_view text, std::size_t cap = 16384);

// What ran, for an exit summary: "<K> programs run, <U> through unbounded lines".
std::string proc_starts_line(const ProcHostStatus &status);

// arisrv's forms (ARIADNE_STDIO.md 5.10, IO-P3), without its "[arisrv] " prefix. A server
// document's arguments may come from clients, so where a `*` line or --proc-allow-any lets them
// through unchecked the operator is told so, in their words:
//   WARNING: --proc-allow-any: the server document <path> may run any program on this host, with
//     any arguments; text that clients send can reach them unchecked
//   WARNING: --proc-allow 'tool *': the server document <path> may run tool with any arguments;
//     text that clients send can reach them unchecked
// Empty when there is nothing to warn of.
std::vector<std::string> proc_server_warnings(const ProcHostStatus &status,
                                              const std::string &document);
// The `relay up` line's field: "programs=off", "programs=<N> lines", "programs=<N> lines, <M>
// unbounded" or "programs=any".
std::string proc_relay_field(const ProcHostStatus &status);

// Whether `app`'s host passed --proc-allow-any: (has? "proc.any") for its outermost document.
bool proc_allows_any(cvc::app &app);
inline constexpr const char *kProcAnyToken = "proc.any";

// Where `app`'s events go; null for nowhere. Called on the thread that runs the program (a
// background worker), never under the host's lock.
void set_proc_event_sink(cvc::app &app, std::function<void(const ProcEvent &)> sink);

// `app`'s events as lines (proc_event_line) to `write`, one at a time, until the handle it returns
// is destroyed; never after. A host keeps the handle no longer than what `write` writes to. With
// `refusals_per_second`, at most that many refusal lines are written in any second; the rest are
// counted, and the count is written as "proc refused: <n> more not logged (at most <N> a
// second)" before the next refusal line or when the handle goes (arisrv: 10).
std::shared_ptr<void> log_proc_events(cvc::app &app, std::function<void(const std::string &)> write,
                                      bool with_args = false, unsigned refusals_per_second = 0);

// What a mounted document may run, from its proc.run grant (grants.h, MountGrants): with
// `every`, whatever the host's lines allow; otherwise the host's lines its `entries` cover
// (proc_entry_covers). Never --proc-allow-any, which is the outermost document's alone.
struct ProcGrant {
  bool every = false;
  std::vector<std::string> entries;
};

// Bind the proc-* verbs into `env` for a program whose scope is `scope`, parking on `host`, when
// `app`'s programs are on. The outermost document's runtime calls it (Runtime::Impl::
// install_host_verbs); cvc exec calls it for its one program. With `grant`, a mount's: a call
// runs only through a line the grant covers.
void bind_proc_verbs(cvc::app &app, const cvc::state_exec::environment_ptr &env,
                     cvc::state_exec::async_host &host, const std::string &scope,
                     std::shared_ptr<const ProcGrant> grant = nullptr);
// The same for a program with a context, a document's: proc-spawn and proc-kill too, whose programs
// are kept in its document_scope. `ictx` outlives `env`.
void bind_proc_verbs(cvc::app &app, const cvc::state_exec::environment_ptr &env,
                     cvc::state_exec::intrinsics_context &ictx,
                     std::shared_ptr<const ProcGrant> grant = nullptr);

// What a document's runtime asks of proc-spawn's programs in `doc`, on its scheduler's thread. A
// scope is a program's root path; one includes those under it, and "" is every one.
//
// The handles of the programs of `scope` that have not ended ("proc:3").
std::vector<std::string> scope_programs(cvc::state_exec::document_scope *doc,
                                        const std::string &scope);
// The scopes that have one, each once.
std::vector<std::string> program_scopes(cvc::state_exec::document_scope *doc);
// End them, as their scope ends: told to stop, without waiting, their channels closed and released,
// and forgotten, so none of them uses the scheduler any more. What ended ones left unread in their
// channels is released too. With `nested` false, those of `scope` itself alone. How many were live.
std::size_t close_scope_programs(cvc::state_exec::document_scope *doc, const std::string &scope,
                                 bool nested = true);
// Whether one of them reads or writes the channel `key` (a scheduler key): who waits there goes on.
bool program_uses(cvc::state_exec::document_scope *doc, const std::string &key);
// The document's processes run on `sched` from now on (none of its programs does): a program's
// channel is read there as it was where it was made.
void keep_program_channels(cvc::state_exec::document_scope *doc,
                           cvc::state_exec::scheduler_base &sched);

// Whether `name` is one of the proc-* verbs (proc-run, and IO-9b's proc-spawn and proc-kill), with
// or without "-async": a relay's client environments refuse them outright.
bool is_proc_verb(const std::string &name);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_PROC_HOST_H

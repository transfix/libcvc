#ifndef CVC_CORE_PROCESS_H
#define CVC_CORE_PROCESS_H

// cvc::process — find the running program, start another one beside it (what a demo gallery's
// launcher needs: arigl's Demos menu, the examples' C++ demos), and run a program to completion
// with its output captured (the DSL's proc-run, docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a). Native
// only: a WebAssembly build has no other program to start, so there self_path() is empty,
// spawn_detached() fails and run() starts nothing.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
namespace process {

// The running program's own file: GetModuleFileNameW, _NSGetExecutablePath, the FreeBSD and NetBSD
// sysctls, argv[0] resolved against the working directory or PATH (OpenBSD, which keeps no path),
// Haiku's app image, or /proc/self/exe (Linux). Empty where the platform can't say.
std::filesystem::path self_path();

// Start argv[0] with the rest of argv as its arguments, and don't wait for it. argv[0] is a path
// (not looked up on PATH). True once the program is running.
bool spawn_detached(const std::vector<std::string> &argv);

// ---- Windows command lines -----------------------------------------------------------------
//
// Windows passes a program one command line, which the program splits itself. These build one that
// CommandLineToArgvW (and the Microsoft C runtime since 2008) splits back into exactly the
// arguments given, and split one by those rules. They are plain text functions, on every platform,
// so tests and fuzz_win_cmdline check them anywhere; on Windows they are also checked against
// CommandLineToArgvW itself. UTF-8 in and out: the quoting only ever looks at ASCII.

// One argument, quoted only when it must be: empty, or holding a space, tab, newline, vertical tab
// or '"'. Inside quotes, backslashes before a '"' or the closing quote are doubled and a '"' is
// escaped.
std::string quote_windows_arg(std::string_view arg);

// The program's path, between quotes (argv[0] takes no escapes: a path holds no '"'), then each
// argument quoted. Throws std::invalid_argument for a NUL anywhere or a '"' in the path.
std::string windows_command_line(const std::string &program, const std::vector<std::string> &args);

// A command line split as CommandLineToArgvW splits it: argv[0] runs to the next '"' when it
// starts with one, else to the next space or control character (dropped), and escapes nothing;
// then spaces and tabs part the arguments, and nothing else does. In the arguments, 2n
// backslashes before a '"' are n and the '"' opens or closes quoting; 2n+1 are n and a literal
// '"'; other backslashes are literal. In a run of '"', every third one, counting the quote that
// opened, is a literal '"': so '""' inside quotes is a '"' that also ends them, and '"""' outside
// them is a '"'. Checked against Windows' own on Windows (ariadne_proc_test, fuzz_win_cmdline).
std::vector<std::string> split_windows_command_line(std::string_view line);

// Whether Windows would hand `path` to cmd.exe, which parses the arguments again (CVE-2024-24576's
// class): a .bat or .cmd file, in any case, with any trailing dots and spaces (which Windows drops
// from a name) ignored. A plain name test, on every platform; run() and a policy refuse such a file
// on Windows.
bool is_windows_batch_file(const std::filesystem::path &path);

// ---- finding a program -----------------------------------------------------------------------

// `name` as a program: an absolute path to a regular file as it is; a bare name (no '/' or '\')
// looked up in `path_list` (PATH's form: ';'-separated on Windows, ':' elsewhere), on Windows as
// `name`, then `name.exe`, then `name.com`, and elsewhere where it is executable. Empty when it is
// not found, or when `name` is a relative path with a separator (it would depend on the working
// folder).
std::filesystem::path find_program(const std::string &name, const std::string &path_list);

// ---- running a program to completion ---------------------------------------------------------

// Whether this build can run programs (false in a browser or WASI build).
bool can_run();

// What to run, and its bounds.
struct RunRequest {
  std::filesystem::path program; // absolute, never looked up (find_program does that)
  std::vector<std::string> args; // its arguments, argv[1] on
  std::string input;             // written to its stdin, which is then closed ("" closes it now)
  // Its whole environment: nothing of this process's is passed unless it is here.
  std::vector<std::pair<std::string, std::string>> env;
  std::filesystem::path cwd;         // its working folder; empty: this process's
  double timeout = 30;               // seconds, then it is stopped; 0 or below: none
  std::size_t max_output = 1u << 20; // bytes kept of each of stdout and stderr
  double kill_grace = 2;             // POSIX: seconds from SIGTERM to SIGKILL when it is stopped
};

// How it went.
struct RunResult {
  bool started = false;
  std::string error; // why it did not start ("" once it did)
  long long pid = 0;
  long long code = -1; // its exit code; -1 when a signal ended it
  // The signal that ended it ("SIGKILL", "SIGSEGV", ... or "signal N"), "" when it exited. On
  // Windows, which has no signals, one the host stopped reads "SIGKILL", as it would on POSIX.
  std::string signal;
  std::string out, err; // what it wrote, each cut at max_output
  bool out_truncated = false, err_truncated = false;
  bool timed_out = false; // stopped at its timeout
  bool stopped = false;   // stopped because `stop` said so
  double ms = 0;          // from its start to its end
};

// Run `req.program` with `req.args` and wait for it, as Python's
// subprocess.run(capture_output=True) does, with no shell. It gets three pipes and nothing else: on
// POSIX the descriptors above 2 are closed (close_range, or a loop) and every signal's default and
// mask are restored; on Windows only its three pipe ends are inherited
// (PROC_THREAD_ATTRIBUTE_HANDLE_LIST) and it has no window of its own. It runs in a group of its
// own (POSIX: setsid; Windows: a job object that kills it and its children when closed, and a new
// process group), so a Ctrl-C at the terminal reaches only this process, and when it ends or is
// stopped its own children are stopped too. On Linux it dies with this process (PR_SET_PDEATHSIG;
// macOS has no such thing); on Windows the job closes with this process. A Windows batch file is
// refused (is_windows_batch_file).
//
// Its stdin gets `req.input`, then EOF. Its stdout and stderr are read as it runs, so it never
// blocks on a full pipe; past max_output each is drained and dropped, and *_truncated set.
// `stop`, when given, is asked about every 20 ms: once it says true, or the timeout passes, the
// program is stopped (POSIX: SIGTERM to its group, SIGKILL kill_grace seconds later; Windows: its
// job terminated at once). `on_start`, when given, is called once with its pid, as soon as it
// runs. Thread-safe: each call is its own; it blocks the calling thread until the program and
// what it started have ended. On Linux the program dies with the thread that called this
// (PR_SET_PDEATHSIG names a thread), which waits for it anyway.
RunResult run(const RunRequest &req, const std::function<bool()> &stop = {},
              const std::function<void(long long pid)> &on_start = {});

} // namespace process
} // namespace cvc

#endif // CVC_CORE_PROCESS_H

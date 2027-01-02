#ifndef CVC_CORE_PROCESS_H
#define CVC_CORE_PROCESS_H

// cvc::process — find the running program, start another one beside it (what a demo gallery's
// launcher needs: arigl's Demos menu, the examples' C++ demos), run a program to completion with
// its output captured (the DSL's proc-run, docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a), and run one
// whose stdin, stdout and stderr are used while it runs (Stream: proc-spawn, IO-9b). Native only: a
// WebAssembly build has no other program to start, so there self_path() is empty, spawn_detached()
// fails, and run() and Stream::start start nothing.
//
// Every string given here is UTF-8: a program's arguments, its environment and the text of a path.
// On Windows that is not what std::filesystem::path::string() gives (the ANSI code page), so a
// path's text is taken with path_utf8 and a path made from text with utf8_path.

#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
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

// A path's text as UTF-8, and a path from UTF-8 text (on POSIX, the bytes as they are).
std::string path_utf8(const std::filesystem::path &path);
std::filesystem::path utf8_path(std::string_view utf8);

// Start argv[0] with the rest of argv as its arguments, and don't wait for it. argv[0] is a path
// (not looked up on PATH); every argument is UTF-8 (path_utf8 for a path). True once the program
// is running.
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

// A command line split as the Microsoft C runtime (UCRT) splits it for main() or wmain(), which
// differs from CommandLineToArgvW in two places: argv[0] is quoted and unquoted by each '"' and
// runs to a space or tab outside quotes ("C:\dir"\ari.exe is one argument), and inside quotes
// '""' is a literal '"' and quoting goes on (cmd's "say ""hi""" is 'say "hi"'). Backslashes as
// above. Used to read a host's own command line wide, split as its narrow argv was.
std::vector<std::string> split_crt_command_line(std::string_view line);

// Whether Windows would hand `path` to cmd.exe, which parses the arguments again (CVE-2024-24576's
// class): a .bat or .cmd file, in any case, with any trailing dots and spaces (which Windows drops
// from a name) ignored. A plain name test, on every platform; run() and a policy refuse such a file
// on Windows.
bool is_windows_batch_file(const std::filesystem::path &path);

// Windows: the first character of the UTF-8 `arg` that a program reading its command line in the
// ANSI code page (a C main(), not wmain) would get as ASCII punctuation or a space by Windows'
// best-fit conversion: in code page 1252, U+FF0F as '/', U+FF3C as '\', U+FF0E as '.', U+FF1A as
// ':', U+FF0D as '-' and U+FF02 as '"'. A check made on the UTF-8 text does not hold for what such
// a program reads, so a policy refuses the argument. Checked in the process's code page and the
// system's (a program without a UTF-8 manifest gets the system's). 0 when there is none, and
// always on POSIX, where a program gets its arguments' bytes as they are. A letter or digit, or '?'
// for a character the code page lacks, is let through (refusing those would refuse every accented
// name in code page 932): such a program may read a {path} as the name of something else, a link
// whose name is those letters ('ｌｎ' as 'ln') among them (ARIADNE_STDIO.md 5.10).
char32_t best_fit_ascii(std::string_view arg);

// Windows: `arg` (UTF-8) as a program with a C main() reads it, in each code page best_fit_ascii
// looks at, back in UTF-8 ('ＣＯＭ３' as 'COM3' in code page 1252). None elsewhere, or where that
// code page is UTF-8.
std::vector<std::string> narrow_readings(std::string_view arg);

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
  // Tests only: on Linux, the child skips close_range and closes what /proc/self/fd lists, as it
  // does where close_range fails (a kernel before 5.9, a seccomp filter), so that path is run; and
  // where the listing fails it exits (127) rather than close by a loop that would hide it.
  bool close_by_listing = false;
};

// How it went.
struct RunResult {
  bool started = false;
  // Why it did not start; or, once it did, why how it ended is not known (POSIX: its exit status
  // was lost, as when this process ignores SIGCHLD; then code is -1 and signal ""). "" otherwise.
  std::string error;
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
// POSIX the descriptors above 2 are closed (close_range on Linux, closefrom on the BSDs, a loop on
// macOS and Haiku, which on macOS stops at 65536; on Linux, where close_range fails, as on a kernel
// before 5.9 or under a seccomp filter, each descriptor /proc/self/fd lists, else a loop that stops
// at 65536) and every signal's default and mask are
// restored; on Windows only its three pipe ends are inherited (PROC_THREAD_ATTRIBUTE_HANDLE_LIST)
// and it has no window of its own. It runs in a group of its own (POSIX: setsid; Windows: a job
// object that kills it and its children when closed, and a new process group), so a Ctrl-C at the
// terminal reaches only this process, and when it ends or is stopped its own children are stopped
// too. It dies with this process on Linux (PR_SET_PDEATHSIG), FreeBSD (procctl's
// PROC_PDEATHSIG_CTL) and Windows (the job closes with this process); macOS, OpenBSD, NetBSD and
// Haiku have no such call, so there it outlives a host that crashes. A Windows batch file is
// refused (is_windows_batch_file).
//
// Its stdin gets `req.input`, then EOF. Its stdout and stderr are read as it runs, so it never
// blocks on a full pipe; past max_output each is drained and dropped, and *_truncated set.
// `stop`, when given, is asked about every 20 ms: once it says true, or the timeout passes, the
// program is stopped (POSIX: SIGTERM to its group, and SIGKILL to it once the program itself has
// ended, kill_grace seconds later at most; Windows: its job terminated at once). `on_start`, when
// given, is called once with its pid, as soon as it runs. Thread-safe: each call is its own; it
// blocks the calling thread until the program and what it started have ended. On Linux the program
// dies with the thread that called this (PR_SET_PDEATHSIG names a thread), which waits for it
// anyway. On POSIX it reaps its own child: where this process ignores SIGCHLD (or another thread
// reaps it first), the exit status is lost, and `error` says so.
RunResult run(const RunRequest &req, const std::function<bool()> &stop = {},
              const std::function<void(long long pid)> &on_start = {});

// ---- running a program with its streams open ---------------------------------------------------

// What each of a streamed program's stdin, stdout and stderr is: a pipe to this process, or the
// null device (NUL, /dev/null): an end at once on stdin, and what is written to it dropped.
enum class StdioMode { pipe, null };

// The most bytes one read or one write of a Stream moves, and the default of its input_room.
inline constexpr std::size_t kStreamChunk = 65536;

// What to run (as RunRequest's, but with no timeout and nothing captured), and its streams.
struct StreamRequest {
  std::filesystem::path program; // absolute, never looked up (find_program does that)
  std::vector<std::string> args; // its arguments, argv[1] on
  // Its whole environment: nothing of this process's is passed unless it is here.
  std::vector<std::pair<std::string, std::string>> env;
  std::filesystem::path cwd; // its working folder; empty: this process's
  StdioMode in = StdioMode::pipe, out = StdioMode::pipe, err = StdioMode::pipe;
  std::size_t chunk = kStreamChunk;      // the most bytes one `output` call brings
  std::size_t input_room = kStreamChunk; // what write() holds beyond one message
  double kill_grace = 2;         // POSIX: seconds from SIGTERM to SIGKILL when it is stopped
  bool close_by_listing = false; // tests only: RunRequest's
};

// How a streamed program ended.
struct StreamExit {
  long long code = -1; // its exit code; -1 when a signal ended it
  // The signal that ended it, by name, as RunResult's: never a number of this system's. On Windows
  // one that stop() ended reads "SIGKILL".
  std::string signal;
  double ms = 0;        // from its start to its end
  bool stopped = false; // stop() (or the Stream's destructor) ended it, or asked it to end
  std::string error;    // why how it ended is not known (RunResult's), "" otherwise
};

// What a Stream tells its owner. Each is called on a thread of the Stream's own, never while the
// Stream holds a lock, so it may call any of the Stream's functions but its destructor. Any may be
// empty. The calls for one descriptor come in order; on Windows, those for stdout, for stderr and
// for stdin, and `gone`, may come at the same time, from different threads.
struct StreamHandlers {
  // The program wrote `bytes` to `fd` (1 or 2): at most StreamRequest::chunk of them, and never
  // more than grant() gave for that descriptor.
  std::function<void(int fd, std::string bytes)> output;
  // `fd` has ended: the program and what it started closed it and all it held was delivered, or
  // close_output() closed it. Once for each descriptor that is a pipe, and its last call.
  std::function<void(int fd)> output_end;
  // `bytes` that write() took have gone to the program: one call for each write() taken, in order,
  // with its size. So an owner that waits for it before it writes again holds one message at most.
  std::function<void(std::size_t bytes)> input_written;
  // Nothing more reaches the program's stdin: it closed it, or it ended, before close_input() did.
  // What was not written is dropped. Once at most.
  std::function<void()> input_end;
  // The program has ended, and what it left in its group: nothing of it runs any more. What it
  // wrote may still be unread, so its outputs and `exit` may come much later. Once, before `exit`.
  std::function<void()> gone;
  // It has ended, and so have both of its outputs. The last call of all, and once.
  std::function<void(const StreamExit &)> exit;
};

// A program whose stdin, stdout and stderr are used while it runs, started as run() starts one: no
// shell, three descriptors and nothing else, a group or job of its own, the same end with this
// process, and the same refusals. It is run() without the capture, the timeout and the wait.
//
// Every queue between the two is bounded, both ways (ARIADNE_STDIO.md 5.10, S5):
//
// - **Output is read against credit.** Nothing is read from stdout or stderr until grant() says
//   how many bytes its owner takes, and no more than that is. With no credit the pipe fills and the
//   program blocks in its own write, as in a shell pipeline. A Stream keeps no output of its own.
// - **Input is taken while there is room.** write() takes one message of any size when nothing is
//   waiting to be written, else while what waits is at most input_room bytes, and says `full`
//   otherwise. input_written says when a message has left it.
//
// **What it wrote before it ended is never lost for want of credit:** its outputs end once they
// are read to their end, however long after its exit the credit comes, and `exit` follows them.
// Something that left its group may hold an output open after the program and its group have ended.
// One that still has credit and brings nothing for 2 s is given up; after a stop() (POSIX), each
// ends once what it held then is read, whatever still comes.
//
// Threads: on POSIX one for each program, which forks it, waits for it and moves its bytes (Linux
// ends the program with the thread that forked it, PR_SET_PDEATHSIG, so the caller's thread must
// not); on Windows one more for each pipe. The functions below are thread-safe and none but
// start() and the destructor blocks.
class Stream {
public:
  // Start `req`'s program; null, with `error` saying why, when it does not start. It blocks until
  // the program runs or could not (its exec's answer). Handlers may be called before it returns.
  static std::unique_ptr<Stream> start(const StreamRequest &req, StreamHandlers handlers,
                                       std::string &error);
  // stop(), close both outputs and wait for the program's end: at most kill_grace on POSIX, for a
  // program that ignores SIGTERM. No handler runs once it returns. An owner that must not wait
  // calls stop(), close_output(1) and close_output(2) itself, and destroys the Stream once ended().
  // stop() comes first: a program whose output closes may end of that, before a stop that comes
  // later, which then neither asks it to clean up nor counts it as stopped.
  ~Stream();
  Stream(const Stream &) = delete;
  Stream &operator=(const Stream &) = delete;

  long long pid() const;

  // Let `bytes` more of `fd` (1 or 2) be read and given to `output`.
  void grant(int fd, std::size_t bytes);
  // The owner takes no more of `fd`: its pipe is closed, so the program's next write to it fails
  // (EPIPE, and SIGPIPE on POSIX), as `head` ends what feeds it. output_end follows.
  void close_output(int fd);

  enum class Write {
    taken,  // it will be written, in order, or dropped with input_end
    full,   // no room: write it again after an input_written
    closed, // close_input() was called, the program's stdin has ended, or it is the null device
  };
  // Queue `bytes` for the program's stdin. An empty message is taken and written as nothing.
  Write write(std::string bytes);
  // Its stdin ends once what write() took has been written: the program reads EOF.
  void close_input();

  // Stop it, without waiting: SIGTERM to its group and SIGKILL kill_grace seconds later on POSIX;
  // on Windows its job is terminated at once. On POSIX, what it started has that grace too when
  // the program itself ends sooner, for as long as one of them holds one of its outputs: with none
  // held (both closed, or the null device), or where its exit status is lost (run()), the group
  // gets its SIGKILL at the program's end. Its outputs still end as they would (above), and a stop
  // after its end bounds them too. Once: a second does nothing.
  void stop();
  // Whether `exit` has been called and returned: its destructor then has nothing to wait for.
  bool ended() const;

private:
  struct Impl;
  explicit Stream(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

} // namespace process
} // namespace cvc

#endif // CVC_CORE_PROCESS_H

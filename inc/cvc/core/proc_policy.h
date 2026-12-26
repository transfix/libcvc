#ifndef CVC_CORE_PROC_POLICY_H
#define CVC_CORE_PROC_POLICY_H

// cvc::process — which OS programs a host lets its documents run, with which arguments
// (docs/roadmap/ARIADNE_STDIO.md 5.10, S11, IO-P2, IO-P10).
//
// A host names each program and the arguments it may take, one line each:
//
//   git status --short
//   git log --oneline -n {int}
//   convert {path} -resize {int}x{int} {path}
//   tool --check {text}...
//   tool *
//
// - The first word is the program: an absolute path, or a name found on PATH when the line is
//   added. Either is fixed to its absolute path then (ProcLine::path); a document names it as the
//   line writes it. On Windows a batch file (.bat, .cmd) is refused: cmd.exe would parse its
//   arguments again.
// - Each later word is a literal the argument must equal, or holds typed placeholders:
//     {int}   an optional '-' and 1-18 digits
//     {word}  letters, digits, '.', '_' and '-', not starting with '-'
//     {path}  a relative path that stays under the working folder: not absolute, no '..' segment
//             (nor one starting '. ' or '.. ', which Windows trims to '.' or '..'), no ':', not
//             starting with '-'. It ends its word, and only literal text with no '/' or '\'
//             (nor, on Windows, ':') comes before it (--out={path}, out_{path}), so the host can
//             resolve it and check it again from each place in that text
//             (ArgPattern::path_offset)
//     {text}  any text, not starting with '-'
//   A placeholder may sit inside a word ({int}x{int}, --level={int}); `{{` and `}}` are literal
//   braces. No placeholder takes a control character (C0, DEL, C1) or text that is not UTF-8.
// - `{text}...` as the last word takes any number of further arguments, each a {text}.
// - No placeholder matches an argument that starts with '-': a word that starts with a placeholder
//   never matches one, so a document can't slip in an option the line didn't write.
// - A line whose only argument word is `*` takes any arguments for its program (an unbounded line:
//   hosts warn of it). A bare name takes none.
//
// A call is allowed when one line for its program matches it: the same number of arguments (or
// more, with {text}...), each matching its word. Before any matching, check_arg_shape bounds the
// call: at most 256 arguments, 32 KiB in all, and no NUL.
//
// The matcher is linear: each word is compiled to a small automaton (a Thompson NFA over bytes)
// and an argument is walked once, keeping the set of states it could be in; nothing recurses or
// backtracks, unlike std::regex, whose matching can overflow the stack on a long input (the class
// of transfix/libcvc#1929). fuzz_proc_pattern fuzzes the parser and the matcher.
//
// A policy file holds `allow LINE` lines, `env NAME` and `env NAME=VALUE` lines, and the limit
// lines (`max-live N`, `timeout S`, `max-output BYTES`, `channel-capacity BYTES`, `kill-grace S`,
// `rate N`); `#` starts a comment.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace cvc {
namespace process {

// What a call may be, before any line is asked.
inline constexpr std::size_t kMaxProcArgs = 256;
inline constexpr std::size_t kMaxProcArgBytes = 32 * 1024; // Windows' command line is 32,767

// "" when `args` are at most kMaxProcArgs, kMaxProcArgBytes in all and hold no NUL; else why not.
std::string check_arg_shape(const std::vector<std::string> &args);

// Whether `s` is UTF-8 with no control character (C0, DEL, or C1: U+0080-U+009F): the text a
// placeholder may take.
bool placeholder_text(std::string_view s);

// "64KiB", "1MiB", "2GiB", "512", "512B": a size in bytes. False for anything else, or past 2^62.
bool parse_byte_size(std::string_view text, std::uint64_t &out);

// One argument word of a line, compiled.
class ArgPattern {
public:
  // `word` compiled into `out`: "" or why not (an unknown placeholder, a lone brace, a {path} that
  // does not end its word, or has a placeholder or a '/' or '\' before it, a word too long or with
  // too many placeholders, a control character).
  static std::string compile(std::string_view word, ArgPattern &out);

  // Whether `arg` matches: linear in its length.
  bool matches(std::string_view arg) const;
  // The word as written.
  const std::string &text() const { return text_; }
  // Whether it holds no placeholder.
  bool literal() const { return placeholders_ == 0; }
  // When it ends in {path}: where the path starts in a matching argument (the length of the literal
  // before it). std::string::npos otherwise.
  std::size_t path_offset() const { return path_offset_; }

  // The automaton (public for its own tests): a node's edges consume one byte in a set; its
  // epsilons move without one. Node 0 starts; `accept` ends.
  struct Edge {
    std::uint64_t bytes[4] = {0, 0, 0, 0};
    std::uint32_t to = 0;
    bool has(unsigned char c) const { return (bytes[c >> 6] >> (c & 63)) & 1u; }
  };
  struct Node {
    std::vector<Edge> edges;
    std::vector<std::uint32_t> eps;
  };
  const std::vector<Node> &nodes() const { return nodes_; }

private:
  std::string text_;
  std::string literal_; // a word with no placeholder: the text it matches, its braces unescaped
  std::vector<Node> nodes_;
  std::uint32_t accept_ = 0;
  std::size_t placeholders_ = 0;
  bool starts_with_placeholder_ = false;
  std::size_t path_offset_ = std::string::npos;
  friend class PatternBuilder;
};

// One allow line.
struct ProcLine {
  std::string text;              // as written, one space between words: "git log -n {int}"
  std::string program;           // its first word, as a document names it
  std::filesystem::path path;    // where the host found it
  bool any = false;              // `*`: any arguments (unbounded)
  bool rest = false;             // its last word is {text}...
  std::vector<ArgPattern> words; // the argument words, but {text}...

  // Whether `args` match it (check_arg_shape first). `why`, when given and they don't: the first
  // argument that does not, or the count.
  bool matches(const std::vector<std::string> &args, std::string *why = nullptr) const;
};

// The limits a policy file sets; a host's flag overrides each (ProcLimits below).
struct ProcLimitLines {
  std::optional<int> max_live;
  std::optional<double> timeout;
  std::optional<std::uint64_t> max_output;
  std::optional<std::uint64_t> channel_capacity;
  std::optional<double> kill_grace;
  std::optional<int> rate;
};

// What bounds a document's programs (IO-P6), with their defaults.
struct ProcLimits {
  int max_live = 8;                           // live programs per document
  double timeout = 30;                        // seconds a run may take; a call may ask for less
  std::uint64_t max_output = 1u << 20;        // bytes kept of each captured stream
  std::uint64_t channel_capacity = 64u << 10; // each streaming channel (IO-9b)
  double kill_grace = 2;                      // POSIX: SIGTERM to SIGKILL
  int rate = 60;                              // starts per minute per document
};

// The names every program gets from the host's environment, where the host has them (IO-P5, S13):
// PATH, HOME, TMPDIR, LANG, LC_ALL and TZ on POSIX; PATH, PATHEXT, SystemRoot, SystemDrive, windir,
// TEMP, TMP, USERPROFILE and LANG on Windows.
std::vector<std::string> clean_env_names();

// Whether `name` is a name an environment line may add: 1-128 of A-Z a-z 0-9 _ . ( ) -, not
// starting with a digit, '.' or '-'.
bool valid_env_name(std::string_view name);

// A host's programs: its lines, its environment names and the limits its policy files set.
class ProcPolicy {
public:
  // Add an allow line ("git log -n {int}", no `allow` word), its program found on `path_list`
  // (PATH). "" or why not; nothing is added then.
  std::string allow(std::string_view line, const std::string &path_list);
  // Add a policy file's lines. "" or why not, naming the file and the line; nothing of the file is
  // kept then.
  std::string load_file(const std::string &file, const std::string &path_list);
  // Parse a policy's text (load_file's), `where` naming it in errors.
  std::string load_text(std::string_view text, const std::string &where,
                        const std::string &path_list);
  // Add an environment name: NAME (its value read from the host's environment) or NAME=VALUE.
  std::string add_env(std::string_view spec);

  const std::vector<ProcLine> &lines() const { return lines_; }
  const ProcLimitLines &limit_lines() const { return limits_; }
  // The environment names added, each with the value its line set (nullopt: the host's).
  const std::vector<std::pair<std::string, std::optional<std::string>>> &env() const {
    return env_;
  }
  // How many lines are unbounded (`*`).
  std::size_t unbounded() const;

  // The line that allows `program` (as a document names it) with `args`, or null; then `why`, when
  // given, says why none does. check_arg_shape first.
  const ProcLine *match(const std::string &program, const std::vector<std::string> &args,
                        std::string *why = nullptr) const;

  // The environment the policy's programs may get, read from the host's (`getenv`) once: the
  // clean names and the env lines, each with the host's value or the line's own. A name the host
  // does not have is left out.
  std::vector<std::pair<std::string, std::string>>
  environment(const std::function<std::optional<std::string>(const std::string &)> &getenv) const;

private:
  std::vector<ProcLine> lines_;
  std::vector<std::pair<std::string, std::optional<std::string>>> env_;
  ProcLimitLines limits_;
};

// What one call's environment is: all of `snapshot` (ProcPolicy::environment), or with `only` (a
// call's chosen names) only those, each of which must be in it. On Windows names compare without
// regard to case. "" in `why` unless a chosen name is not one of the host's.
std::vector<std::pair<std::string, std::string>>
choose_env(const std::vector<std::pair<std::string, std::string>> &snapshot,
           const std::vector<std::string> *only, std::string &why);

// Where a {path} argument or a call's cwd points, checked again once resolved: `rel` (relative,
// UTF-8, on every platform) under `root` (an existing folder) must stay under `root`'s own
// canonical form at every step. It holds no '..' component (a link before one would make the
// system and this check climb from different places), and on Windows no component that ends in a
// space or a dot (which Windows drops from some components and not others), holds ':' (a drive,
// or a stream, which opens where a link leads) or names a device ('COM3', 'aux.txt'; or 'ＣＯＭ３',
// which a program with a C main() reads as 'COM3' in code page 1252). Each component that is
// there is resolved (a symbolic link or junction followed; on Windows looked up past MAX_PATH as
// well, where a program's shorter text reaches the same place through links); a link to
// something not there is refused (the program would create it, wherever it leads); past the
// first component that is not there, the rest names what does not exist yet, under the last one
// that does. `root` may be as a host joins it ('/', '.', doubled separators). "" or why not.
//
// The check holds when the call is made. A link made under the folder after it (by another
// program the policy allows: git checkout, tar, unzip, ln) is followed when the program opens the
// path, so a policy should not allow a line that makes links beside one that writes through a
// {path} (ARIADNE_STDIO.md 5.10).
std::string check_path_under(const std::filesystem::path &root, std::string_view rel);

} // namespace process
} // namespace cvc

#endif // CVC_CORE_PROC_POLICY_H

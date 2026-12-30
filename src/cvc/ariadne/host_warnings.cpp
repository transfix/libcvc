// A runtime host's live warnings — see inc/cvc/ariadne/host_warnings.h.

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/web_document.h>
#include <cvc/state/state_exec/stdio_edge.h> // each_stdio_line
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <io.h>
#define ARIADNE_ISATTY _isatty
#define ARIADNE_FILENO _fileno
#else
#include <unistd.h>
#define ARIADNE_ISATTY isatty
#define ARIADNE_FILENO fileno
#endif

namespace cvc {
namespace ariadne {

namespace {
// The runtime's warnings mostly begin with its own name ("ari: on_tick: ..."); the host's prefix
// already says it.
std::string trimmed(const std::string &runtime, const std::string &w) {
  const std::string own = runtime + ": ";
  return w.rfind(own, 0) == 0 ? w.substr(own.size()) : w;
}
} // namespace

std::string labelled_lines(const std::string &label, const std::string &text) {
  return label + ": " + text + "\n";
}

LiveWarnings::LiveWarnings(std::string runtime, std::string log_path, Live live)
    : LiveWarnings(std::move(runtime), std::move(log_path), live != Live::log_only) {}

void LiveWarnings::use_edge(cvc::state_exec::stdio_edge *) {}

bool LiveWarnings::flush(double) { return true; }

void LiveWarnings::eprint(const std::string &text, const std::string &) { print(text); }

LiveWarnings::LiveWarnings(std::string runtime, std::string log_path,
                           bool stderr_when_not_a_terminal)
    : runtime_(std::move(runtime)), logPath_(std::move(log_path)) {
  if (logPath_.empty())
    if (const char *env = std::getenv("ARIADNE_LOG"))
      logPath_ = env;
  if (!logPath_.empty()) {
    log_ = std::fopen(logPath_.c_str(), "a");
    if (!log_)
      error_ = "--log " + logPath_ + ": " + std::strerror(errno);
  }
  toStderr_ = stderr_when_not_a_terminal && !ARIADNE_ISATTY(ARIADNE_FILENO(stderr));
}

LiveWarnings::~LiveWarnings() {
  if (log_)
    std::fclose(log_);
}

void LiveWarnings::write_log(const char *kind, const std::string &text) {
  if (!log_)
    return;
  char when[32] = "";
  const std::time_t now = std::time(nullptr);
  if (const std::tm *t = std::localtime(&now))
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", t);
  std::fprintf(log_, "%s %s: %s: %s\n", when, runtime_.c_str(), kind, text.c_str());
  std::fflush(log_);
}

void LiveWarnings::log(const std::string &warning) {
  write_log("warning", trimmed(runtime_, warning));
}

void LiveWarnings::operator()(const std::string &warning) {
  ++count_;
  latest_ = trimmed(runtime_, warning);
  latestAt_ = std::chrono::steady_clock::now();
  write_log("warning", latest_);
  if (toStderr_) {
    std::fprintf(stderr, "%s: warning: %s\n", runtime_.c_str(), latest_.c_str());
    std::fflush(stderr);
  }
  report_warning(warning);
}

void LiveWarnings::print(const std::string &line, const std::string &) {
  // A label on every line of it, so a newline in a document's text can't start a line that looks
  // like the host's own (S10).
  cvc::state_exec::each_stdio_line(line + "\n", [this](std::string_view each) {
    ++prints_;
    const std::string shown(each); // escaped: no NUL for %s to stop at
    write_log("print", shown);
    if (toStderr_) {
      std::fprintf(stderr, "%s: print: %s\n", runtime_.c_str(), shown.c_str());
      std::fflush(stderr);
      return;
    }
    heldPrints_.push_back(shown);
    if (heldPrints_.size() > kHeldPrints)
      heldPrints_.pop_front();
  });
}

std::string LiveWarnings::notice(double seconds) const {
  if (!count_ ||
      std::chrono::steady_clock::now() - latestAt_ > std::chrono::duration<double>(seconds))
    return {};
  std::string n = runtime_ + ": warning: " + latest_;
  if (n.size() > 300) // a few lines at most: the log and the summary have all of it
    n = n.substr(0, 297) + "...";
  // How many so far, and where to read them all: the log, else the list at exit (on stderr each
  // came as it happened, and the exit only counts them).
  std::string more = count_ > 1 ? std::to_string(count_) + " warnings" : std::string();
  const std::string where = log_ ? "in " + logPath_ : toStderr_ ? "" : "listed at exit";
  if (!more.empty() && !where.empty())
    more += "; ";
  more += where;
  if (!more.empty())
    n += "  (" + more + ")";
  return n;
}

void LiveWarnings::summarize(const std::vector<std::string> &rest) const {
  // What the programs printed while the screen was the UI's (print()): each line held, then how
  // many there were and where they all are.
  if (!toStderr_) {
    if (prints_ > heldPrints_.size())
      std::fprintf(stderr, "%s: print: (the first %zu not kept; the last %zu follow)\n",
                   runtime_.c_str(), prints_ - heldPrints_.size(), heldPrints_.size());
    for (const std::string &line : heldPrints_)
      std::fprintf(stderr, "%s: print: %s\n", runtime_.c_str(), line.c_str());
  }
  if (prints_)
    std::fprintf(stderr, "%s: %zu line%s printed while the document ran (%s)\n", runtime_.c_str(),
                 prints_, prints_ == 1 ? "" : "s", log_ ? ("all in " + logPath_).c_str() : "above");
  if (!toStderr_) {
    for (const std::string &w : rest)
      std::fprintf(stderr, "%s: warning: %s\n", runtime_.c_str(), trimmed(runtime_, w).c_str());
    return;
  }
  if (count_)
    std::fprintf(stderr, "%s: %zu warning%s while the document ran (above)\n", runtime_.c_str(),
                 count_, count_ == 1 ? "" : "s");
}

} // namespace ariadne
} // namespace cvc

// A runtime host's live warnings — see inc/cvc/ariadne/host_warnings.h.

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cvc/ariadne/host_warnings.h>
#include <cvc/ariadne/web_document.h>
#include <cvc/state/state_exec/builtins.h> // escape_controls, fd_is_terminal
#include <cvc/state/state_exec/stdio_edge.h>
#include <string_view>
#include <thread>
#include <utility>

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
  std::string out;
  cvc::state_exec::each_stdio_line(text, [&](std::string_view line) {
    out += label;
    out += ": ";
    out += line;
    out += '\n';
  });
  return out;
}

LiveWarnings::LiveWarnings(std::string runtime, std::string log_path, Live live)
    : runtime_(std::move(runtime)), logPath_(std::move(log_path)) {
  if (logPath_.empty())
    if (const char *env = std::getenv("ARIADNE_LOG"))
      logPath_ = env;
  if (!logPath_.empty()) {
    log_ = std::fopen(logPath_.c_str(), "a");
    if (!log_)
      error_ = "--log " + logPath_ + ": " + std::strerror(errno);
  }
  summary_ = live != Live::always; // its lines are all there, in order: nothing to count
#ifdef _WIN32
  crlf_ = summary_; // as the C library's text mode wrote these lines; a pipe's stay LF
#endif
  toStderr_ =
      live == Live::always || (live == Live::not_a_terminal && !cvc::state_exec::fd_is_terminal(2));
}

LiveWarnings::~LiveWarnings() {
  if (own_)
    use_edge(nullptr); // with its 2 s
  else
    (void)flush();
  if (log_)
    std::fclose(log_);
}

void LiveWarnings::use_edge(cvc::state_exec::stdio_edge *edge) {
  if (own_ && !own_->finish(std::chrono::seconds(2)))
    own_->drop_stuck();
  own_.reset();
  edge_ = edge;
}

void LiveWarnings::own_edge() {
  if (edge_)
    return;
  std::fflush(stderr);
  own_ = std::make_unique<cvc::state_exec::stdio_edge>();
  edge_ = own_.get();
}

void LiveWarnings::say(const std::string &lines) {
  own_edge();
  std::string text;
  for (const char c : lines) {
    if (c == '\n' && own_ && crlf_)
      text += '\r';
    text += c;
  }
  (void)edge_->write_escaped(cvc::state_exec::stdio_name::err, text);
}

bool LiveWarnings::flush(double seconds) {
  if (!edge_)
    return true;
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(seconds);
  while (edge_->queued(cvc::state_exec::stdio_name::err) > 0 &&
         !edge_->gone(cvc::state_exec::stdio_name::err)) {
    if (std::chrono::steady_clock::now() >= until)
      return false;
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  return true;
}

void LiveWarnings::write_log(const std::string &kind, std::string_view text) {
  if (!log_)
    return;
  char when[32] = "";
  const std::time_t now = std::time(nullptr);
  if (const std::tm *t = std::localtime(&now))
    std::strftime(when, sizeof when, "%Y-%m-%d %H:%M:%S", t);
  const std::string line = std::string(when) + " " + runtime_ + ": " + kind + ": ";
  std::fwrite(line.data(), 1, line.size(), log_);
  std::fwrite(text.data(), 1, text.size(), log_);
  std::fputc('\n', log_);
  std::fflush(log_);
}

void LiveWarnings::write_stderr(const std::string &kind, std::string_view text) {
  own_edge();
  std::string line = runtime_ + ": " + kind + ": ";
  line += text;
  if (own_ && crlf_)
    line += '\r';
  line += '\n';
  if (edge_->room(cvc::state_exec::stdio_name::err) == 0 ||
      !edge_->write_escaped(cvc::state_exec::stdio_name::err, line))
    ++stderrDropped_;
}

void LiveWarnings::log(const std::string &warning) {
  cvc::state_exec::each_stdio_line(trimmed(runtime_, warning),
                                   [this](std::string_view line) { write_log("warning", line); });
}

void LiveWarnings::operator()(const std::string &warning) {
  ++count_;
  latest_ = cvc::state_exec::escape_controls(trimmed(runtime_, warning));
  latestAt_ = std::chrono::steady_clock::now();
  cvc::state_exec::each_stdio_line(trimmed(runtime_, warning), [this](std::string_view line) {
    write_log("warning", line);
    if (toStderr_)
      write_stderr("warning", line);
  });
  report_warning(warning);
}

void LiveWarnings::take(const char *kind, const std::string &text, const std::string &mount,
                        std::size_t &n) {
  const auto page = &n == &eprints_ ? report_stderr : report_stdout;
  // The mount goes before the colon a line's own text comes after, so no text can claim one.
  const std::string label =
      mount.empty() ? std::string(kind)
                    : std::string(kind) + " [" + cvc::state_exec::stdio_label(mount) + "]";
  // The message's end is a line's, so an empty print shows as an empty line.
  cvc::state_exec::each_stdio_line(text + "\n", [&](std::string_view line) {
    ++n;
    write_log(label, line);
    page(mount.empty() ? std::string(line)
                       : "[" + cvc::state_exec::stdio_label(mount) + "] " + std::string(line));
    if (toStderr_) {
      write_stderr(label, line);
      return;
    }
    held_.push_back(label + ": " + std::string(line));
    if (held_.size() > kHeldPrints)
      held_.pop_front();
  });
}

void LiveWarnings::print(const std::string &text, const std::string &mount) {
  take("print", text, mount, prints_);
}

void LiveWarnings::eprint(const std::string &text, const std::string &mount) {
  take("stderr", text, mount, eprints_);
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

void LiveWarnings::summarize(const std::vector<std::string> &rest) {
  if (!flush())
    return; // its reader is stuck: these lines would be too
  const char *const name = runtime_.c_str();
  // What the programs wrote while the screen was the UI's: each line held, then how many there
  // were and where they all are.
  if (stderrDropped_) {
    const std::string dropped = runtime_ + ": " + std::to_string(stderrDropped_) +
                                " lines on stderr dropped: its reader was behind\n";
    if (summary_)
      std::fputs(dropped.c_str(), stderr);
    else
      say(dropped);
  }
  if (!summary_)
    return;
  const std::size_t lines = prints_ + eprints_;
  if (!toStderr_) {
    if (lines > held_.size())
      std::fprintf(stderr, "%s: print: (the first %zu not kept; the last %zu follow)\n", name,
                   lines - held_.size(), held_.size());
    for (const std::string &line : held_)
      std::fprintf(stderr, "%s: %s\n", name, line.c_str());
  }
  const std::string where = log_ ? "all in " + logPath_ : std::string("above");
  if (prints_)
    std::fprintf(stderr, "%s: %zu line%s printed while the document ran (%s)\n", name, prints_,
                 prints_ == 1 ? "" : "s", where.c_str());
  if (eprints_)
    std::fprintf(stderr, "%s: %zu line%s written to stderr while the document ran (%s)\n", name,
                 eprints_, eprints_ == 1 ? "" : "s", where.c_str());
  if (!toStderr_) {
    for (const std::string &w : rest)
      std::fputs(labelled_lines(runtime_ + ": warning", trimmed(runtime_, w)).c_str(), stderr);
    return;
  }
  if (count_)
    std::fprintf(stderr, "%s: %zu warning%s while the document ran (above)\n", name, count_,
                 count_ == 1 ? "" : "s");
}

} // namespace ariadne
} // namespace cvc

// Ariadne — a host letting its documents run OS programs. See inc/cvc/ariadne/proc_host.h.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/grants.h> // proc_entry_covers: a mount's proc.run grant
#include <cvc/ariadne/proc_host.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/core/text.h>
#include <cvc/state/state_exec/exceptions.h>
#include <cvc/state/state_exec/intrinsics.h>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h> // GetEnvironmentVariableW
#endif

#include "proc_call.h"

namespace cvc {
namespace ariadne {

using namespace proc_detail;

namespace {

namespace se = cvc::state_exec;
namespace pr = cvc::process;
namespace fs = std::filesystem;
using steady = std::chrono::steady_clock;

struct proc_host_slot {
  const std::shared_ptr<Leaving> leaving = std::make_shared<Leaving>();
  static constexpr const char *app_slot = "cvc.ariadne.proc-host";
  std::mutex m;
  std::shared_ptr<ProcHost> host;
  std::function<void(const ProcEvent &)> sink; // kept across a second enable
};

#if defined(_WIN32)
// UTF-16 text in code page `page` (CP_UTF8, or CP_ACP: what a narrow main() reads), each character
// it can't hold replaced, never a throw: an unpaired surrogate becomes U+FFFD.
std::string narrow_of(std::wstring_view w, UINT page) {
  if (w.empty())
    return std::string();
  const int n = WideCharToMultiByte(page, 0, w.data(), static_cast<int>(w.size()), nullptr, 0,
                                    nullptr, nullptr);
  std::string s(static_cast<std::size_t>(n > 0 ? n : 0), '\0');
  if (n > 0)
    WideCharToMultiByte(page, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr,
                        nullptr);
  return s;
}

std::wstring wide_of(std::string_view utf8) {
  if (utf8.empty())
    return std::wstring();
  const int n =
      MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
  std::wstring w(static_cast<std::size_t>(n > 0 ? n : 0), L'\0');
  if (n > 0)
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), n);
  return w;
}
#endif

// The host's own environment variable, in UTF-8 (on Windows read wide: the CRT's narrow copy is
// in the ANSI code page).
std::optional<std::string> host_env(const std::string &name) {
#if defined(_WIN32)
  std::wstring wname;
  for (char c : name)
    wname.push_back(static_cast<wchar_t>(static_cast<unsigned char>(c))); // names are ASCII
  std::wstring w(256, L'\0');
  for (;;) { // again if it grew between the calls
    SetLastError(ERROR_SUCCESS);
    const DWORD got =
        GetEnvironmentVariableW(wname.c_str(), w.data(), static_cast<DWORD>(w.size()));
    if (got == 0) {
      if (GetLastError() == ERROR_ENVVAR_NOT_FOUND)
        return std::nullopt;
      return std::string();
    }
    if (got < w.size()) {
      w.resize(got);
      return narrow_of(w, CP_UTF8);
    }
    w.assign(got, L'\0'); // `got` counts the NUL
  }
#else
  const char *v = std::getenv(name.c_str());
  return v ? std::optional<std::string>(v) : std::nullopt;
#endif
}

std::string host_path() { return host_env("PATH").value_or(std::string()); }

} // namespace

ProcHostPtr proc_detail::current_host(cvc::app &app) {
  proc_host_slot &s = app.slot<proc_host_slot>();
  std::lock_guard<std::mutex> lock(s.m);
  return s.host;
}

void Leaving::add(std::shared_ptr<pr::Stream> stream) {
  std::vector<std::shared_ptr<pr::Stream>> over; // destroyed outside the lock
  std::lock_guard<std::mutex> lock(m_);
  for (std::size_t i = streams_.size(); i-- > 0;)
    if (streams_[i]->ended()) {
      over.push_back(std::move(streams_[i]));
      streams_.erase(streams_.begin() + static_cast<std::ptrdiff_t>(i));
    }
  streams_.push_back(std::move(stream));
}

std::string proc_detail::as_text(const std::string &s) {
  if (cvc::text::is_valid_utf8(s))
    return s;
  std::string out;
  out.reserve(s.size());
  for (std::size_t i = 0; i < s.size();)
    cvc::text::encode(cvc::text::decode(s, i), out);
  return out;
}

void proc_detail::raise(const char *verb, const char *cls, const std::string &message) {
  throw se::dsl_error(cls, std::string(verb) + ": " + message);
}

namespace {

std::string type_of(const se::value_t &v) { return v.type_name(); }

const std::string *string_of(const se::value_t &v) { return std::get_if<std::string>(&v.v); }

bool is_nil(const se::value_t &v) { return std::holds_alternative<std::monostate>(v.v); }

// A call's arguments, as strings: TypeError for anything else, ValueError past the bounds.
std::vector<std::string> call_args(const char *verb, const se::value_t &v) {
  if (is_nil(v))
    return {};
  const auto *lp = std::get_if<se::list_ptr>(&v.v);
  if (!lp || !*lp)
    raise(verb, "TypeError", "ARGS is a list of strings, not " + type_of(v));
  if ((*lp)->size() > pr::kMaxProcArgs)
    raise(verb, "ValueError",
          std::to_string((*lp)->size()) + " arguments, past the " +
              std::to_string(pr::kMaxProcArgs) + " a call may pass");
  std::vector<std::string> out;
  out.reserve((*lp)->size());
  for (std::size_t i = 0; i < (*lp)->size(); ++i) {
    const se::value_t &e = (**lp)[i];
    const std::string *s = string_of(e);
    if (!s)
      raise(verb, "TypeError",
            "argument " + std::to_string(i + 1) + " is " + type_of(e) + ", not a string");
    out.push_back(*s);
  }
  if (std::string why = pr::check_arg_shape(out); !why.empty())
    raise(verb, "ValueError", why);
  return out;
}

// What a call asked for beyond its program and arguments.
struct CallOpts {
  SharedOpts shared; // env, cwd, binary
  std::string input;
  std::optional<double> timeout;
};

CallOpts call_opts(const se::value_t &v) {
  constexpr const char *verb = "proc-run";
  CallOpts o;
  if (is_nil(v))
    return o;
  const auto *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    raise(verb, "TypeError",
          "OPTS is a dict (stdin, timeout, env, cwd, binary), not " + type_of(v));
  for (const auto &[key, tag] : **d) {
    const se::value_t &value = tag;
    if (key == "stdin") {
      if (const std::string *s = string_of(value))
        o.input = *s;
      else if (const auto *b = std::get_if<se::bytes_value>(&value.v))
        o.input = b->data;
      else if (!is_nil(value))
        raise(verb, "TypeError", "stdin is a string or bytes, not " + type_of(value));
    } else if (key == "timeout") {
      double t = 0;
      if (const auto *i = std::get_if<int64_t>(&value.v))
        t = static_cast<double>(*i);
      else if (const auto *f = std::get_if<double>(&value.v))
        t = *f;
      else if (!is_nil(value))
        raise(verb, "TypeError", "timeout is a number of seconds, not " + type_of(value));
      if (!is_nil(value)) {
        if (!(t > 0) || !std::isfinite(t))
          raise(verb, "ValueError", "timeout is a number of seconds above 0");
        o.timeout = t;
      }
    } else if (!shared_opt(verb, key, value, o.shared)) {
      raise(verb, "ValueError",
            "'" + key + "' is not an option (stdin, timeout, env, cwd, binary)");
    }
  }
  return o;
}

} // namespace

bool proc_detail::shared_opt(const char *verb, const std::string &key, const se::value_t &value,
                             SharedOpts &o) {
  if (key == "env") {
    if (is_nil(value))
      return true;
    const auto *lp = std::get_if<se::list_ptr>(&value.v);
    if (!lp || !*lp)
      raise(verb, "TypeError", "env is a list of names, not " + type_of(value));
    std::vector<std::string> names;
    for (const se::value_t &e : **lp) {
      const std::string *s = string_of(e);
      if (!s)
        raise(verb, "TypeError", "env is a list of names: " + type_of(e) + " is not one");
      names.push_back(*s);
    }
    o.env = std::move(names);
  } else if (key == "cwd") {
    if (const std::string *s = string_of(value))
      o.cwd = *s;
    else if (!is_nil(value))
      raise(verb, "TypeError", "cwd is a folder's relative path, not " + type_of(value));
  } else if (key == "binary") {
    o.binary = value.is_truthy();
  } else {
    return false;
  }
  return true;
}

void proc_detail::emit(const ProcHostPtr &h, const ProcEvent &e) {
  std::function<void(const ProcEvent &)> sink;
  {
    std::lock_guard<std::mutex> lock(h->m);
    sink = h->sink;
  }
  if (sink)
    sink(e);
}

void proc_detail::refuse(const ProcHostPtr &h, const Caller &who, const char *cls,
                         const std::string &reason) {
  ProcEvent e;
  e.kind = ProcEvent::Kind::refused;
  e.program = who.program;
  e.scope = who.scope;
  e.args.resize(who.argc); // the count only: a refusal's arguments are never logged
  e.reason = reason;
  emit(h, e);
  raise(who.verb, cls, who.program + ": " + reason);
}

namespace {

// The line of the host's that allows the call, of those a mount's grant covers (ProcGrant); `why`
// as ProcPolicy::match says it, or that the grant does not reach the program.
const pr::ProcLine *granted_match(const pr::ProcPolicy &policy, const ProcGrant &g,
                                  const std::string &program, const std::vector<std::string> &args,
                                  std::string *why) {
  if (g.every)
    return policy.match(program, args, why);
  std::string first_why;
  bool named = false, granted = false;
  for (const pr::ProcLine &l : policy.lines()) {
    if (l.program != program)
      continue;
    named = true;
    if (std::none_of(g.entries.begin(), g.entries.end(),
                     [&](const std::string &e) { return proc_entry_covers(e, l.text); }))
      continue;
    granted = true;
    std::string w;
    if (l.matches(args, &w))
      return &l;
    if (first_why.empty())
      first_why = w;
  }
  if (why)
    *why = !named     ? program + " is not a program this host allows"
           : !granted ? "its proc.run grant does not reach " + program
                      : "no line it was granted for " + program + " takes these arguments (" +
                            first_why + ")";
  return nullptr;
}

} // namespace

CheckedCall proc_detail::check_call(const ProcHostPtr &h, const char *verb,
                                    const std::string &scope,
                                    const std::shared_ptr<const ProcGrant> &grant,
                                    const se::value_t &prog, const se::value_t &args,
                                    const SharedOpts &opts) {
  const std::string *name = string_of(prog);
  if (!name || name->empty())
    raise(verb, "TypeError", "PROGRAM is a program's name or absolute path, a string");
  CheckedCall c;
  const std::string &program = *name;
  const std::vector<std::string> argv = call_args(verb, args);
  c.who = {verb, scope, program, argv.size()};

  // Which line allows it, or --proc-allow-any.
  std::string why;
  const pr::ProcLine *line = grant ? granted_match(h->policy, *grant, program, argv, &why)
                                   : h->policy.match(program, argv, &why);
  if (line) {
    c.path = line->path;
    c.line = line->text;
    c.unbounded = line->any;
  } else if (h->any && !grant) { // the outermost document's alone
    c.path = pr::find_program(program, host_path());
    if (c.path.empty())
      refuse(h, c.who, "PermissionError",
             program.find_first_of("/\\") == std::string::npos
                 ? "not found on PATH"
                 : "a program is a name on PATH or an absolute path");
#if defined(_WIN32)
    if (pr::is_windows_batch_file(c.path))
      refuse(h, c.who, "PermissionError", "a batch file: cmd.exe would parse its arguments again");
#endif
    c.line = "--proc-allow-any";
    c.unbounded = true;
  } else {
    refuse(h, c.who, "PermissionError", why);
  }

  // Where it starts, and each {path} resolved from there.
  fs::path dir = h->cwd;
  if (!opts.cwd.empty()) {
    if (std::string bad = pr::check_path_under(h->cwd, opts.cwd); !bad.empty())
      refuse(h, c.who, "PermissionError", "cwd: " + bad);
    dir = h->cwd / pr::utf8_path(opts.cwd);
    std::error_code ec;
    if (!fs::is_directory(dir, ec))
      raise(verb, "ValueError", "cwd: '" + opts.cwd + "' is not a folder");
  }
  // A {path} with literal text before it (--out={path}, out_{path}) is checked from each place in
  // that text: whichever part of the argument the program opens, it stays under the folder.
  if (line)
    for (std::size_t i = 0; i < line->words.size() && i < argv.size(); ++i)
      if (const std::size_t at = line->words[i].path_offset(); at != std::string::npos)
        for (std::size_t from = 0; from <= at; ++from)
          if (from == at || (static_cast<unsigned char>(argv[i][from]) & 0xC0) != 0x80)
            if (std::string bad = pr::check_path_under(dir, std::string_view(argv[i]).substr(from));
                !bad.empty())
              refuse(h, c.who, "PermissionError", bad);
#if defined(_WIN32)
  // What a line promises holds for the text; a program with a C main() reads its best fit in the
  // ANSI code page, where U+FF0F is '/' and U+FF0D '-' (best_fit_ascii).
  if (line && !c.unbounded)
    for (std::size_t i = 0; i < argv.size(); ++i)
      if (const char32_t fit = pr::best_fit_ascii(argv[i]); fit != 0) {
        char code[16];
        std::snprintf(code, sizeof code, "U+%04X", static_cast<unsigned>(fit));
        refuse(h, c.who, "PermissionError",
               "argument " + std::to_string(i + 1) + " holds " + code +
                   ", which a program reading its command line in the ANSI code page gets as "
                   "ASCII punctuation");
      }
#endif

  c.cwd = dir;
  if (opts.env) {
    c.env = pr::choose_env(h->env, &*opts.env, why);
    if (!why.empty())
      raise(verb, "ValueError", "env: " + why);
  } else {
    c.env = h->env;
  }
  c.args = argv;
  return c;
}

void proc_detail::enter(const ProcHostPtr &h, const Caller &who) {
  enum class Room { yes, live, rate } room = Room::yes;
  {
    std::lock_guard<std::mutex> lock(h->m);
    ScopeUse &u = h->use[who.scope];
    const steady::time_point now = steady::now();
    while (!u.starts.empty() && now - u.starts.front() > std::chrono::minutes(1))
      u.starts.pop_front();
    if (u.live >= h->limits.max_live)
      room = Room::live;
    else if (static_cast<int>(u.starts.size()) >= h->limits.rate)
      room = Room::rate;
    else {
      ++u.live;
      u.starts.push_back(now);
    }
  }
  if (room == Room::live)
    refuse(h, who, "RuntimeError",
           std::to_string(h->limits.max_live) +
               " programs are running for this document already (--proc-max-live)");
  if (room == Room::rate)
    refuse(h, who, "RuntimeError",
           std::to_string(h->limits.rate) +
               " programs started for this document in the last minute (--proc-rate)");
}

void proc_detail::leave(const ProcHostPtr &h, const std::string &scope) {
  std::lock_guard<std::mutex> lock(h->m);
  if (auto it = h->use.find(scope); it != h->use.end() && it->second.live > 0)
    --it->second.live;
}

ProcEvent proc_detail::start_event(const CheckedCall &call) {
  ProcEvent e;
  e.kind = ProcEvent::Kind::start;
  e.program = call.who.program;
  e.path = pr::path_utf8(call.path);
  e.scope = call.who.scope;
  e.line = call.line;
  e.unbounded = call.unbounded;
  e.args = call.args;
  return e;
}

namespace {

se::async_work proc_run_work(const ProcHostPtr &h, const std::string &scope,
                             const std::shared_ptr<const ProcGrant> &grant,
                             std::span<const se::value_t> args) {
  constexpr const char *verb = "proc-run";
  if (!h->on->load())
    raise(verb, "RuntimeError", "the host has turned programs off");
  if (args.empty() || args.size() > 3)
    raise(verb, "TypeError", "expected (proc-run PROGRAM [ARGS] [OPTS])");
  const CallOpts opts = call_opts(args.size() > 2 ? args[2] : se::value_t());
  CheckedCall c = check_call(h, verb, scope, grant, args[0],
                             args.size() > 1 ? args[1] : se::value_t(), opts.shared);

  pr::RunRequest req;
  req.program = c.path;
  req.args = c.args;
  req.env = c.env;
  req.input = opts.input;
  req.cwd = c.cwd;
  req.timeout = opts.timeout ? std::min(*opts.timeout, h->limits.timeout) : h->limits.timeout;
  req.max_output = static_cast<std::size_t>(h->limits.max_output);
  req.kill_grace = h->limits.kill_grace;

  se::async_work work;
  work.kernel = [h, c = std::move(c), binary = opts.shared.binary,
                 req = std::move(req)](se::async_call &call) -> se::value_t {
    // Room for one more, under the document's limits (checked here, as it starts, not when the
    // call was made: a call that waited for another to end gets that one's place).
    enter(h, c.who);
    struct Release {
      const ProcHostPtr &h;
      const std::string &scope;
      ~Release() { leave(h, scope); }
    } release{h, c.who.scope};

    ProcEvent start = start_event(c);
    const std::string &program = c.who.program;
    const pr::RunResult r = pr::run(
        req, [&call] { return call.cancel_requested(); },
        [&](long long pid) {
          {
            std::lock_guard<std::mutex> lock(h->m);
            start.n = ++h->next_n;
            ++h->starts;
            if (start.unbounded)
              ++h->unbounded_starts;
          }
          start.pid = pid;
          emit(h, start);
        });
    if (!r.started)
      raise(verb, "RuntimeError", program + " did not start: " + r.error);
    ProcEvent end = start;
    end.kind = ProcEvent::Kind::exit;
    end.args.clear();
    end.code = r.code;
    end.signal = r.signal;
    end.timed_out = r.timed_out;
    end.ms = r.ms;
    end.out_bytes = r.out.size();
    end.err_bytes = r.err.size();
    emit(h, end);
    if (!r.error.empty()) // it ran, but how it ended is not known (its exit status was lost)
      raise(verb, "RuntimeError", program + ": " + r.error);
    const auto stream = [binary](const std::string &s) {
      return binary ? se::make_bytes(s) : se::value_t(as_text(s));
    };
    return se::make_dict({
        {"code", r.signal.empty() ? se::value_t(static_cast<int64_t>(r.code)) : se::value_t()},
        {"stdout", stream(r.out)},
        {"stderr", stream(r.err)},
        {"truncated", se::value_t(r.out_truncated || r.err_truncated)},
        {"signal", r.signal.empty() ? se::value_t() : se::value_t(r.signal)},
        {"timed_out", se::value_t(r.timed_out)},
        {"ms", se::value_t(static_cast<int64_t>(std::llround(r.ms)))},
    });
  };
  return work;
}

} // namespace

namespace {
#if defined(_WIN32)
// This process's arguments as its C runtime split them, in the ANSI code page (empty for a wmain),
// and its wide command line split by the same rules (split_crt_command_line), in UTF-8: the same
// arguments, read without best fit.
std::vector<std::string> own_narrow_argv() {
  std::vector<std::string> out;
  if (__argv != nullptr)
    for (int i = 0; i < __argc; ++i)
      out.emplace_back(__argv[i] != nullptr ? __argv[i] : "");
  return out;
}

std::vector<std::string> own_wide_argv() {
  return pr::split_crt_command_line(narrow_of(GetCommandLineW(), CP_UTF8));
}

// An argument as a whole, and its text after the first '=' (--proc-env=NAME=VALUE), if any.
std::pair<std::string_view, std::string_view> arg_texts(std::string_view arg) {
  const std::size_t eq = arg.find('=');
  return {arg, eq == std::string_view::npos ? std::string_view() : arg.substr(eq + 1)};
}

std::string split_apart(std::size_t wide, std::size_t narrow) {
  return "the command line is " + std::to_string(wide - 1) +
         " arguments, which the C runtime read as " + std::to_string(narrow - 1) +
         " in the ANSI code page";
}
#endif

// A --proc-allow or --proc-env value from a host's argv, as UTF-8: "" in `why`, or why it can't be
// told. On Windows a host's main() gets its argv in the ANSI code page, which changes what is
// outside it ('?' for a character it lacks, a near letter for others: 'Ł' as 'L'), so a value
// that is one of this process's arguments, or an argument's text after its first '=', is read from
// the same argument of the wide command line. Where two such arguments read the same in the code
// page and differ wide, which one it was can't be told: an error. A value that is no argument of
// the process's (a caller's own, as a test's) is UTF-8 as it is.
std::string proc_flag_text(const std::string &value, std::string &why) {
#if defined(_WIN32)
  if (value.empty())
    return value;
  const std::vector<std::string> narrow = own_narrow_argv();
  std::vector<std::size_t> at;
  for (std::size_t i = 1; i < narrow.size(); ++i) {
    const auto [whole, after] = arg_texts(narrow[i]);
    if (whole == value || (!after.empty() && after == value))
      at.push_back(i);
  }
  if (at.empty())
    return value;
  const std::vector<std::string> wide = own_wide_argv();
  if (wide.size() != narrow.size()) {
    why = split_apart(wide.size(), narrow.size());
    return value;
  }
  std::optional<std::string> found;
  for (const std::size_t i : at) {
    const auto [whole, after] = arg_texts(wide[i]);
    for (const std::string_view text : {whole, after}) {
      if (text.empty() || narrow_of(wide_of(text), CP_ACP) != value)
        continue;
      if (found && *found != text) {
        why = "'" + value + "' is how two different arguments read in the ANSI code page ('" +
              *found + "' and '" + std::string(text) + "'): which one it was can't be told";
        return value;
      }
      found = std::string(text);
      break;
    }
  }
  if (!found)
    why = "'" + value + "' reads differently in the command line than in the ANSI code page";
  return found.value_or(value);
#else
  (void)why;
  return value;
#endif
}

// Windows: whether this process's C runtime read its command line as the wide command line is, by
// the same rules: as many arguments, each the code page's form of its wide one, and each that
// reads as a --proc-* flag the very same flag wide, up to its '='. A character the code page turns
// into a space or a '"' (U+3000, U+FF02) splits an argument in two, and one it turns into '-'
// (U+FF0D) makes a flag of another argument, so text a caller passed as one argument could be read
// as a --proc-* flag. "" or why not; "" for a process with no narrow argv.
std::string own_argv_agrees() {
#if defined(_WIN32)
  const std::vector<std::string> narrow = own_narrow_argv();
  if (narrow.empty())
    return std::string();
  const std::vector<std::string> wide = own_wide_argv();
  if (wide.size() != narrow.size())
    return split_apart(wide.size(), narrow.size());
  for (std::size_t i = 1; i < wide.size(); ++i) {
    if (narrow_of(wide_of(wide[i]), CP_ACP) != narrow[i])
      return "argument " + std::to_string(i) + " reads as something else in the ANSI code page";
    if (narrow[i].rfind("--proc-", 0) == 0) {
      // Every flag's name is ASCII, so a narrow name with another byte is no flag in either form
      // ('--proc-café', a document's own argument).
      const std::string_view n(narrow[i]), w(wide[i]);
      const std::string_view name = n.substr(0, n.find('='));
      bool ascii = true;
      for (const char c : name)
        ascii = ascii && static_cast<unsigned char>(c) < 0x80;
      if (ascii && name != w.substr(0, w.find('=')))
        return "argument " + std::to_string(i) + " reads as the flag '" + std::string(name) +
               "' only in the ANSI code page";
    }
  }
  return std::string();
#else
  return std::string();
#endif
}

// Whether one of this process's own arguments is a --proc-* flag (Windows; false elsewhere).
bool own_argv_has_proc_flag() {
#if defined(_WIN32)
  for (const std::string &arg : own_narrow_argv())
    if (arg.rfind("--proc-", 0) == 0)
      return true;
#endif
  return false;
}
} // namespace

std::string apply_proc_flag(ProcHostConfig &config, const std::string &flag,
                            const std::string &raw) {
  // A line's or an environment value's text is UTF-8; a policy file's name stays as the host got
  // it, which is how the host's other file names are opened.
  std::string unread;
  const std::string value =
      flag == "--proc-allow" || flag == "--proc-env" ? proc_flag_text(raw, unread) : raw;
  if (!unread.empty())
    return flag + ": " + unread;
  if (flag == "--proc-allow") {
    if (value.empty())
      return "--proc-allow needs a line: a program and the arguments it may take";
    config.allow.push_back(value);
    return std::string();
  }
  if (flag == "--proc-policy") {
    if (value.empty())
      return "--proc-policy needs a file";
    config.policy_files.push_back(value);
    return std::string();
  }
  if (flag == "--proc-env") {
    const std::string name = value.substr(0, value.find('='));
    if (!pr::valid_env_name(name))
      return "--proc-env is NAME or NAME=VALUE, not '" + value + "'";
    config.env.push_back(value);
    return std::string();
  }
  if (flag.rfind("--proc-", 0) != 0)
    return flag + " is not a --proc-* flag";
  // A limit: read as its policy line is ("--proc-max-live 4" as "max-live 4").
  const std::string key = flag.substr(7);
  pr::ProcPolicy one;
  const std::string why = one.load_text(key + " " + value, flag, std::string());
  if (!why.empty()) {
    const std::size_t at = why.find(": ");
    return flag + ": " + (at == std::string::npos ? why : why.substr(at + 2));
  }
  const pr::ProcLimitLines &l = one.limit_lines();
  const auto keep = [](auto &into, const auto &from) {
    if (from)
      into = from;
  };
  keep(config.limits.max_live, l.max_live);
  keep(config.limits.timeout, l.timeout);
  keep(config.limits.max_output, l.max_output);
  keep(config.limits.channel_capacity, l.channel_capacity);
  keep(config.limits.kill_grace, l.kill_grace);
  keep(config.limits.rate, l.rate);
  return std::string();
}

std::string proc_flags_help() {
  return "  --proc-allow LINE      let the document run a program, with the arguments LINE\n"
         "                         gives: 'git log --oneline -n {int}' ({int}, {word}, {path},\n"
         "                         {text}, {text}...; 'tool *' takes any; repeatable)\n"
         "  --proc-policy FILE     ... the allow, env and limit lines in FILE (repeatable)\n"
         "  --proc-env NAME[=V]    programs also get NAME from this environment, or set to V\n"
         "  --proc-allow-any       the document may run ANY program, with any arguments\n"
         "  --proc-max-live N      at most N of its programs at once (8)\n"
         "  --proc-timeout S       a run takes at most S seconds (30)\n"
         "  --proc-max-output B    keep at most B bytes of each output stream (1MiB)\n"
         "  --proc-channel-capacity B  each streaming channel's size (64KiB)\n"
         "  --proc-kill-grace S    from SIGTERM to SIGKILL (2)\n"
         "  --proc-rate N          at most N starts a minute (60)\n";
}

std::string enable_proc(cvc::app &app, const ProcHostConfig &config) {
  if (!config.enabled())
    return std::string();
  if (!pr::can_run())
    return "--proc-*: this build cannot run programs";
  // The flags came from this process's narrow argv: on Windows it must read as the wide command
  // line does, or a flag could be text of another argument's.
  if (own_argv_has_proc_flag())
    if (std::string why = own_argv_agrees(); !why.empty())
      return "--proc-*: " + why;
  auto h = std::make_shared<ProcHost>();
  const std::string path = host_path();
  for (const std::string &line : config.allow)
    if (std::string why = h->policy.allow(line, path); !why.empty())
      return "--proc-allow '" + line + "': " + why;
  for (const std::string &file : config.policy_files)
    if (std::string why = h->policy.load_file(file, path); !why.empty())
      return "--proc-policy: " + why;
  for (const std::string &spec : config.env)
    if (std::string why = h->policy.add_env(spec); !why.empty())
      return "--proc-env " + spec + ": " + why;
  h->any = config.allow_any;
  // The limits: the defaults, then the files' lines, then the flags.
  const auto over = [](auto &into, const auto &opt) {
    if (opt)
      into = *opt;
  };
  for (const pr::ProcLimitLines *l : {&h->policy.limit_lines(), &config.limits}) {
    over(h->limits.max_live, l->max_live);
    over(h->limits.timeout, l->timeout);
    over(h->limits.max_output, l->max_output);
    over(h->limits.channel_capacity, l->channel_capacity);
    over(h->limits.kill_grace, l->kill_grace);
    over(h->limits.rate, l->rate);
  }
  if (h->limits.channel_capacity > se::kMaxChannelBytes)
    return "--proc-channel-capacity: a channel holds at most 1GiB";
  h->env = h->policy.environment(host_env);
  std::error_code ec;
  h->cwd = fs::current_path(ec);
  if (ec)
    return "--proc-*: the working folder: " + ec.message();

  proc_host_slot &s = app.slot<proc_host_slot>();
  std::lock_guard<std::mutex> lock(s.m);
  if (s.host)
    s.host->on->store(false);
  h->sink = s.sink;
  h->leaving = s.leaving;
  s.host = std::move(h);
  return std::string();
}

void disable_proc(cvc::app &app) {
  ProcHostPtr h;
  {
    proc_host_slot &s = app.slot<proc_host_slot>();
    std::lock_guard<std::mutex> lock(s.m);
    h = std::move(s.host);
    s.host.reset();
  }
  if (!h)
    return;
  h->on->store(false);
  std::vector<std::function<void()>> stops;
  {
    std::lock_guard<std::mutex> lock(h->m);
    for (const auto &[n, stop] : h->spawned)
      stops.push_back(stop);
  }
  for (const auto &stop : stops)
    stop();
}

ProcHostStatus proc_host_status(cvc::app &app) {
  ProcHostStatus st;
  const ProcHostPtr h = current_host(app);
  if (!h)
    return st;
  st.enabled = true;
  st.any = h->any;
  for (const pr::ProcLine &l : h->policy.lines()) {
    st.lines.push_back(l.text);
    if (l.any)
      st.unbounded_programs.push_back(l.program);
  }
  st.unbounded = st.unbounded_programs.size();
  st.limits = h->limits;
  std::lock_guard<std::mutex> lock(h->m);
  st.starts = h->starts;
  st.unbounded_starts = h->unbounded_starts;
  return st;
}

std::vector<std::string> proc_warnings(const ProcHostStatus &status, const std::string &runtime,
                                       const std::string &document) {
  std::vector<std::string> out;
  if (!status.enabled)
    return out;
  if (status.any)
    out.push_back(runtime + ": --proc-allow-any: " + document +
                  " may run any program on this computer, with any arguments");
  for (const std::string &p : status.unbounded_programs)
    out.push_back(runtime + ": --proc-allow '" + p + " *': " + document + " may run " + p +
                  " with any arguments");
  return out;
}

namespace {
// Whether a log reader may take `cp` for a line break or a change of direction (U+2028, U+2029,
// and the bidi marks, embeddings, overrides and isolates), which a log line writes escaped.
bool breaks_or_turns(char32_t cp) {
  return cp == 0x2028 || cp == 0x2029 || cp == 0x061C || cp == 0x200E || cp == 0x200F ||
         (cp >= 0x202A && cp <= 0x202E) || (cp >= 0x2066 && cp <= 0x2069);
}

// Text from a document, for a log line: each control character (C0, DEL, C1), line separator and
// bidi control, each '"' (an argument is written between them) and each byte that is not UTF-8 as
// \xNN, a backslash doubled, cut at `cap` bytes (between characters) with "..." after.
std::string loggable(std::string_view s, std::size_t cap) {
  static const char hex[] = "0123456789abcdef";
  std::string out;
  for (std::size_t i = 0; i < s.size();) {
    const std::size_t from = i;
    const char32_t cp = cvc::text::decode(s, i);
    const bool malformed = cp == cvc::text::kReplacement && i - from == 1;
    std::string piece;
    if (malformed || cp < 0x20 || (cp >= 0x7f && cp <= 0x9f) || cp == '"' || breaks_or_turns(cp)) {
      for (std::size_t k = from; k < i; ++k) {
        const auto c = static_cast<unsigned char>(s[k]);
        piece += "\\x";
        piece += hex[c >> 4];
        piece += hex[c & 15];
      }
    } else if (cp == '\\') {
      piece = "\\\\";
    } else {
      piece.assign(s.substr(from, i - from));
    }
    if (out.size() + piece.size() > cap) {
      out += "...";
      break;
    }
    out += piece;
  }
  return out;
}
} // namespace

std::string log_line_text(std::string_view text, std::size_t cap) { return loggable(text, cap); }

std::string proc_event_line(const ProcEvent &e, bool with_args) {
  const std::string count = std::to_string(e.args.size()) + " args";
  switch (e.kind) {
  case ProcEvent::Kind::start: {
    std::string line = "proc:" + std::to_string(e.n) + " start " + loggable(e.path, 1024) + " (" +
                       count + ") by " + loggable(e.scope, 256) + " pid " + std::to_string(e.pid) +
                       " via " + loggable(e.line, 1024);
    if (with_args && e.unbounded) {
      line += " args:";
      for (const std::string &a : e.args) {
        const std::string one = " \"" + loggable(a, 256) + "\"";
        if (line.size() + one.size() > 4096) {
          line += " ...";
          break;
        }
        line += one;
      }
    }
    return line;
  }
  case ProcEvent::Kind::exit: {
    const std::string how = e.signal.empty() ? std::to_string(e.code) : e.signal;
    return "proc:" + std::to_string(e.n) + " exit " + how + " after " +
           std::to_string(static_cast<long long>(std::llround(e.ms))) + " ms (" +
           std::to_string(e.out_bytes) + " out, " + std::to_string(e.err_bytes) + " err" +
           (e.timed_out ? ", timed out)" : ")");
  }
  case ProcEvent::Kind::refused:
    return "proc refused: " + loggable(e.program, 256) + " (" + count + ") by " +
           loggable(e.scope, 256) + ": " + loggable(e.reason, 1024);
  }
  return std::string();
}

std::vector<std::string> proc_server_warnings(const ProcHostStatus &status,
                                              const std::string &document) {
  std::vector<std::string> out;
  if (!status.enabled)
    return out;
  const char *const unchecked = "; text that clients send can reach them unchecked";
  if (status.any)
    out.push_back("WARNING: --proc-allow-any: the server document " + document +
                  " may run any program on this host, with any arguments" + unchecked);
  for (const std::string &p : status.unbounded_programs)
    out.push_back("WARNING: --proc-allow '" + p + " *': the server document " + document +
                  " may run " + p + " with any arguments" + unchecked);
  return out;
}

std::string proc_relay_field(const ProcHostStatus &status) {
  if (!status.enabled)
    return "programs=off";
  if (status.any)
    return "programs=any";
  const std::size_t n = status.lines.size();
  std::string f = "programs=" + std::to_string(n) + (n == 1 ? " line" : " lines");
  if (status.unbounded)
    f += ", " + std::to_string(status.unbounded) + " unbounded";
  return f;
}

std::string proc_starts_line(const ProcHostStatus &status) {
  return std::to_string(status.starts) + (status.starts == 1 ? " program" : " programs") +
         " run, " + std::to_string(status.unbounded_starts) + " through unbounded lines";
}

bool proc_allows_any(cvc::app &app) {
  const ProcHostPtr h = current_host(app);
  return h && h->any;
}

void set_proc_event_sink(cvc::app &app, std::function<void(const ProcEvent &)> sink) {
  proc_host_slot &s = app.slot<proc_host_slot>();
  std::lock_guard<std::mutex> lock(s.m);
  s.sink = sink;
  if (s.host) {
    std::lock_guard<std::mutex> inner(s.host->m);
    s.host->sink = std::move(sink);
  }
}

std::shared_ptr<void> log_proc_events(cvc::app &app, std::function<void(const std::string &)> write,
                                      bool with_args, unsigned refusals_per_second) {
  struct Gate {
    std::mutex m;
    std::function<void(const std::string &)> write;
    // refusals_per_second: the second the refusal lines are counted in, how many it has had, and
    // how many were not written.
    unsigned cap = 0;
    bool counting = false;
    std::chrono::steady_clock::time_point second;
    unsigned in_second = 0;
    std::uint64_t dropped = 0;
    void say_dropped() { // under m
      if (dropped && write)
        write("proc refused: " + std::to_string(dropped) + " more not logged (at most " +
              std::to_string(cap) + " a second)");
      dropped = 0;
    }
  };
  auto gate = std::make_shared<Gate>();
  gate->write = std::move(write);
  gate->cap = refusals_per_second;
  set_proc_event_sink(app, [gate, with_args](const ProcEvent &e) {
    const std::string line = proc_event_line(e, with_args);
    std::lock_guard<std::mutex> lock(gate->m);
    if (!gate->write)
      return;
    if (gate->cap && e.kind == ProcEvent::Kind::refused) {
      const auto now = std::chrono::steady_clock::now();
      if (!gate->counting || now - gate->second >= std::chrono::seconds(1)) {
        gate->counting = true;
        gate->second = now;
        gate->in_second = 0;
      }
      if (gate->in_second >= gate->cap) {
        ++gate->dropped;
        return;
      }
      ++gate->in_second;
      gate->say_dropped();
    }
    gate->write(line);
  });
  return std::shared_ptr<void>(nullptr, [gate](void *) {
    std::lock_guard<std::mutex> lock(gate->m);
    gate->say_dropped();
    gate->write = nullptr;
  });
}

void bind_proc_verbs(cvc::app &app, const se::environment_ptr &env, se::async_host &host,
                     const std::string &scope, std::shared_ptr<const ProcGrant> grant) {
  const ProcHostPtr h = current_host(app);
  if (!h)
    return;
  se::async_options io; // the wait is the program's, not the document's: one step
  io.io = true;
  se::register_async_fn(
      env, host, "proc-run",
      [h, scope, grant](std::span<const se::value_t> args) -> se::async_work {
        return proc_run_work(h, scope, grant, args);
      },
      io);
}

void bind_proc_verbs(cvc::app &app, const se::environment_ptr &env, se::intrinsics_context &ictx,
                     std::shared_ptr<const ProcGrant> grant) {
  if (!ictx.host)
    return;
  bind_proc_verbs(app, env, *ictx.host, ictx.root_path, grant);
  if (const ProcHostPtr h = current_host(app))
    bind_spawn_verbs(h, env, &ictx, grant);
}

bool is_proc_verb(const std::string &name) {
  std::string base = name;
  if (base.size() > 6 && base.compare(base.size() - 6, 6, "-async") == 0)
    base.resize(base.size() - 6);
  return base == "proc-run" || base == "proc-spawn" || base == "proc-kill";
}

} // namespace ariadne
} // namespace cvc

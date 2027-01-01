// Asks and grants — see the header. The token table, and the arithmetic of granting: a grant
// bounded by what the granter holds, and what a document holds from what it asked and was granted.

#include <algorithm>
#include <cctype>
#include <cvc/ariadne/grants.h>
#include <cvc/net/net_policy.h> // parse_origin_spec: origins as the network policy reads them
#include <iterator>
#include <optional>

namespace cvc {
namespace ariadne {

namespace {

// Constant data: an array of pointers to string literals, no constructor runs.
constexpr GrantToken kTokens[] = {
    {"delegate.keys", "its on_key: and keys: run for the keys it has the focus for",
     "receive the keys you type while it has the focus"},
    {"delegate.pointer", "its on_pointer: runs for the pointer over its own windows",
     "see the pointer over its windows"},
    {"delegate.signals",
     "its on_signal: runs for the signals passed on to it: an interrupt (Ctrl-C) while it has the "
     "focus, a request to end (SIGTERM, SIGHUP) always; a list in grants: limits which",
     "be told when it is interrupted, or when the shell is asked to end"},
    {"delegate.stdin",
     "it reads the standard input of the document that loads it, where that passes it on "
     "(stdio: {stdin: inherit})",
     "read what you type or pipe into the shell's standard input"},
    {"extend.menubar", "it may add items to the parent's menus", "add items to the shell's menus"},
    {"extend.tray", "its tray icons join the parent's tray", "show icons in the shell's tray"},
    {"extend.context_menu", "it may add items to the right-click menus the parent opens to it",
     "add items to the shell's right-click menus"},
    {"extend.settings", "its settings are a page of the parent's Settings window",
     "add a page to the shell's Settings window"},
    {"access.settings", "it reads and writes the settings the parent shares",
     "change the shell's settings"},
    {"access.settings.read", "it reads the settings the parent shares",
     "read the shell's settings"},
    {"request.main_view", "it may ask to be shown in the main view", "ask to fill the main view"},
    {"request.main_window",
     "it may ask the user to change the main window's look (a picture, a video, a colour, a "
     "gradient, or back to the scene)",
     "change the picture, video or colour behind your windows"},
    {"request.open", "it may ask its shell to open a document as the shell's own application",
     "ask the shell to open other documents"},
    {"net.origin",
     "it reaches the network origins it names in requires: ({name: net.origin, origins: [...]}) "
     "beyond its own",
     "reach other sites on the network"},
    {"proc.run",
     "it runs the programs it names in requires: ({name: proc.run, programs: [...]}), of the "
     "host's lines; a list in grants: limits which",
     "run programs on this computer"},
};

constexpr const char *kDefaults[] = {"extend.tray", "extend.settings"};

bool starts_with(const std::string &s, const char *prefix) { return s.rfind(prefix, 0) == 0; }

bool contains(const std::vector<std::string> &v, const std::string &x) {
  return std::find(v.begin(), v.end(), x) != v.end();
}

void add_once(std::vector<std::string> &v, const std::string &x) {
  if (!contains(v, x))
    v.push_back(x);
}

// proc.run's `entries` narrowed to what `holders` cover, in order: an entry a holder covers, else,
// for an entry that is a bare program, the holders' own lines of it (ARIADNE_STDIO.md 5.10).
std::vector<std::string> narrow_programs(const std::vector<std::string> &entries,
                                         const std::vector<std::string> &holders) {
  std::vector<std::string> out;
  for (const std::string &raw : entries) {
    const std::string e = proc_entry(raw);
    if (e.empty())
      continue;
    if (std::any_of(holders.begin(), holders.end(),
                    [&](const std::string &h) { return proc_entry_covers(h, e); })) {
      add_once(out, e);
    } else if (e.find(' ') == std::string::npos) {
      for (const std::string &h : holders)
        if (proc_entry_program(h) == e)
          add_once(out, proc_entry(h));
    }
  }
  return out;
}

// `a` with only what is in `b` too, in `a`'s order.
std::vector<std::string> intersect(const std::vector<std::string> &a,
                                   const std::vector<std::string> &b) {
  std::vector<std::string> out;
  for (const std::string &x : a)
    if (contains(b, x))
      out.push_back(x);
  return out;
}

} // namespace

std::span<const GrantToken> grant_tokens() { return kTokens; }

bool is_grant_token(const std::string &name) {
  return std::any_of(std::begin(kTokens), std::end(kTokens),
                     [&](const GrantToken &t) { return name == t.name; });
}

std::vector<std::string> default_grants() {
  return std::vector<std::string>(std::begin(kDefaults), std::end(kDefaults));
}

bool held_alone(const std::string &name) {
  return is_grant_token(name) && (starts_with(name, "delegate.") || starts_with(name, "extend.") ||
                                  name == "net.origin" || name == "proc.run");
}

bool GrantSet::covers_signal(const std::string &signal) const {
  return every_signal || contains(signals, signal_name(signal));
}

bool GrantSet::covers_origin(const std::string &origin) const {
  if (every_origin)
    return true;
  const std::string o = policy_origin(origin);
  return !o.empty() && contains(origins, o);
}

bool GrantSet::covers_program(const std::string &entry) const {
  if (every_program)
    return !proc_entry(entry).empty();
  return std::any_of(programs.begin(), programs.end(),
                     [&](const std::string &p) { return proc_entry_covers(p, entry); });
}

bool GrantSet::covers_setting(const std::string &name) const {
  return every_setting || contains(settings, name);
}

bool GrantSet::covers_read_setting(const std::string &name) const {
  return every_read_setting || contains(read_settings, name);
}

std::string GrantBuilder::add(const std::string &token, const std::vector<std::string> *covers) {
  if (!is_grant_token(token))
    return "'" + token + "' is not a grant token";
  const bool settings = token == "access.settings" || token == "access.settings.read";
  if (covers && token != "delegate.signals" && token != "net.origin" && token != "proc.run" &&
      !settings)
    return "'" + token +
           "' takes no list (only delegate.signals, net.origin, access.settings and proc.run do)";
  g_.tokens.insert(token);
  std::string why;
  if (settings) {
    const bool read = token == "access.settings.read";
    if (!covers)
      (read ? bare_read_settings_ : bare_settings_) = true;
    else {
      (read ? listed_read_settings_ : listed_settings_) = true;
      for (const std::string &s : *covers)
        add_once(read ? g_.read_settings : g_.settings, s);
    }
  } else if (token == "delegate.signals") {
    if (!covers)
      bare_signals_ = true;
    else {
      listed_signals_ = true;
      for (const std::string &s : *covers)
        add_once(g_.signals, signal_name(s));
    }
  } else if (token == "net.origin") {
    if (!covers)
      bare_origins_ = true;
    else {
      listed_origins_ = true;
      for (const std::string &o : *covers) {
        std::string bad;
        const std::string p = policy_origin(o, &bad);
        if (p.empty())
          why += (why.empty() ? "" : "; ") + ("'" + o + "' is not an origin: " + bad);
        else
          add_once(g_.origins, p);
      }
    }
  } else if (token == "proc.run") {
    if (!covers)
      bare_programs_ = true;
    else {
      listed_programs_ = true;
      for (const std::string &e : *covers) {
        const std::string p = proc_entry(e);
        if (p.empty())
          why += (why.empty() ? "" : "; ") + std::string("an empty program");
        else
          add_once(g_.programs, p);
      }
    }
  }
  return why;
}

std::string GrantBuilder::ask(const std::string &token) {
  if (!is_grant_token(token))
    return "'" + token + "' is not a grant token";
  g_.ask.insert(token);
  return {};
}

GrantSet GrantBuilder::take() const {
  GrantSet g = g_;
  g.every_signal = bare_signals_ || !listed_signals_;
  g.every_origin = bare_origins_ || !listed_origins_;
  g.every_setting = bare_settings_ || !listed_settings_;
  g.every_read_setting = bare_read_settings_ || !listed_read_settings_;
  g.every_program = bare_programs_ || !listed_programs_;
  if (g.every_program)
    g.programs.clear();
  if (g.every_signal)
    g.signals.clear();
  if (g.every_origin)
    g.origins.clear();
  if (g.every_setting)
    g.settings.clear();
  if (g.every_read_setting)
    g.read_settings.clear();
  for (const std::string &t : g.tokens) // granted outright: nothing to ask
    g.ask.erase(t);
  return g;
}

GrantSet default_grant_set() {
  GrantSet g;
  for (const char *t : kDefaults)
    g.tokens.insert(t);
  return g;
}

GrantSet deny_tokens(GrantSet granted, const std::vector<std::string> &deny) {
  for (const std::string &t : deny) {
    granted.tokens.erase(t);
    granted.ask.erase(t);
  }
  return granted;
}

GrantSet pick_tokens(GrantSet granted, const std::vector<std::string> &pick) {
  std::set<std::string> kept, asked;
  for (const std::string &t : pick) {
    if (granted.has(t))
      kept.insert(t);
    if (granted.asks(t))
      asked.insert(t);
  }
  granted.tokens = std::move(kept);
  granted.ask = std::move(asked);
  return granted;
}

GrantSet answer_asks(GrantSet granted, const std::set<std::string> &allowed,
                     const std::set<std::string> &denied) {
  for (auto t = granted.ask.begin(); t != granted.ask.end();) {
    if (allowed.count(*t)) {
      granted.tokens.insert(*t);
      t = granted.ask.erase(t);
    } else if (denied.count(*t)) {
      t = granted.ask.erase(t);
    } else {
      ++t;
    }
  }
  return granted;
}

bool MountGrants::takes_signal(const std::string &signal) const {
  return holds("delegate.signals") && (every_signal || contains(signals, signal_name(signal)));
}

bool MountGrants::writes_setting(const std::string &name) const {
  return holds("access.settings") && (every_setting || contains(settings, name));
}

bool MountGrants::reaches_setting(const std::string &name) const {
  return writes_setting(name) ||
         (holds("access.settings.read") && (every_read_setting || contains(read_settings, name)));
}

GrantSet bound_grants(GrantSet granted, const MountGrants *parent) {
  // The outermost document passes on every token it grants: it holds no request.* or access.*
  // token itself, yet it is the one that answers them (its main view, what it opens, the settings
  // it shares), so its applications get them only from it (ARIADNE_SHELL.md 4.5, 4.14).
  if (!parent)
    return granted; // alone, it takes every signal and reaches every origin the launcher allows
  std::set<std::string> kept, asked;
  for (const std::string &t : granted.tokens)
    if (parent->holds(t))
      kept.insert(t);
  for (const std::string &t : granted.ask) // what it asks the user for, likewise
    if (parent->holds(t))
      asked.insert(t);
  granted.tokens = std::move(kept);
  granted.ask = std::move(asked);
  if (!parent->every_signal) {
    granted.signals =
        granted.every_signal ? parent->signals : intersect(granted.signals, parent->signals);
    granted.every_signal = false;
  }
  // The parent reaches its own origins (its principal's) and the ones it holds: a grant of
  // net.origin passes on only those it holds.
  granted.origins =
      granted.every_origin ? parent->net_origins : intersect(granted.origins, parent->net_origins);
  granted.every_origin = false;
  // proc.run passes on only the programs the parent may run itself (ARIADNE_STDIO.md 5.10).
  if (!parent->every_program) {
    granted.programs = granted.every_program
                           ? parent->proc_programs
                           : narrow_programs(granted.programs, parent->proc_programs);
    granted.every_program = false;
  }
  return granted;
}

MountGrants hold_grants(const GrantSet &granted, const std::vector<HostRequirement> &asks) {
  MountGrants g;
  g.granted = granted;
  // The defaults hold without being asked for: a loaded application has always had its tray
  // icons and its own Settings page.
  for (const char *t : kDefaults)
    if (granted.has(t))
      g.held.insert(t);
  for (const HostRequirement &req : asks) {
    if (!is_grant_token(req.name))
      continue;
    if (req.name == "net.origin" && !granted.has("net.origin") && granted.asks("net.origin")) {
      add_once(g.asking, req.name); // put to the user first: its origins once allowed
      if (!req.optional)
        add_once(g.waiting, req.name);
      continue;
    }
    if (req.name == "net.origin") {
      bool any = req.origins.empty() && granted.has("net.origin");
      for (const std::string &o : req.origins) {
        std::string bad;
        const std::string p = policy_origin(o, &bad);
        if (!p.empty() && granted.has("net.origin") && granted.covers_origin(p)) {
          add_once(g.net_origins, p);
          any = true;
        } else if (!req.optional) {
          // One the net host could not read would leave every request failing, silently: it is
          // refused here instead, saying why.
          add_once(g.refused, "net.origin " + (p.empty() ? o + " (" + bad + ")" : p));
        }
      }
      if (req.origins.empty() && !granted.has("net.origin") && !req.optional)
        add_once(g.refused, "net.origin");
      if (any)
        g.held.insert("net.origin");
      continue;
    }
    // ARIADNE_STDIO.md 5.10 proc.run: the entries it asks for that the grant covers, a program
    // narrowed to the lines of it the grant lists; a bare ask, what the grant covers.
    if (req.name == "proc.run" && !granted.has("proc.run") && granted.asks("proc.run")) {
      add_once(g.asking, req.name);
      if (!req.optional)
        add_once(g.waiting, req.name);
      continue;
    }
    if (req.name == "proc.run") {
      std::vector<std::string> got;
      bool missing = false;
      if (req.programs.empty()) {
        if (granted.has("proc.run") && granted.every_program)
          g.every_program = true;
        else if (granted.has("proc.run"))
          got = granted.programs;
        missing = !g.every_program && got.empty();
        if (missing && !req.optional)
          add_once(g.refused, "proc.run");
      }
      for (const std::string &e : req.programs) {
        const std::vector<std::string> one = !granted.has("proc.run") ? std::vector<std::string>{}
                                             : granted.every_program
                                                 ? narrow_programs({e}, {proc_entry_program(e)})
                                                 : narrow_programs({e}, granted.programs);
        if (one.empty() && !req.optional)
          add_once(g.refused, "proc.run " + proc_entry(e));
        for (const std::string &p : one)
          add_once(got, p);
      }
      for (const std::string &p : got)
        add_once(g.proc_programs, p);
      if (g.every_program || !g.proc_programs.empty())
        g.held.insert("proc.run");
      continue;
    }
    // Reading the shared settings is part of reading and writing them.
    const bool read = req.name == "access.settings.read";
    const bool given = granted.has(req.name) || (read && granted.has("access.settings"));
    const bool asked = granted.asks(req.name) || (read && granted.asks("access.settings"));
    if (given) {
      g.held.insert(req.name);
    } else if (asked) { // put to the user: held once allowed; a required one waits for it
      add_once(g.asking, req.name);
      if (!req.optional)
        add_once(g.waiting, req.name);
    } else if (!req.optional) {
      add_once(g.refused, req.name);
    }
  }
  if (g.holds("delegate.signals")) {
    g.every_signal = granted.every_signal;
    g.signals = granted.signals;
  }
  if (g.holds("access.settings")) {
    g.every_setting = granted.every_setting;
    g.settings = granted.settings;
  }
  if (g.holds("access.settings.read")) {
    // Read through an access.settings grant (no access.settings.read of its own): what that covers.
    const bool own = granted.has("access.settings.read");
    g.every_read_setting = own ? granted.every_read_setting : granted.every_setting;
    g.read_settings = own ? granted.read_settings : granted.settings;
  }
  return g;
}

MountGrants withdraw_tokens(MountGrants g, const std::set<std::string> &withdrawn) {
  for (const std::string &t : withdrawn)
    g.held.erase(t);
  if (!g.holds("delegate.keys")) {
    g.on_key.clear();
    g.keys.clear();
  }
  if (!g.holds("delegate.pointer"))
    g.on_pointer.clear();
  if (!g.holds("delegate.signals")) {
    g.on_signal.clear();
    g.every_signal = true;
    g.signals.clear();
  }
  if (!g.holds("net.origin"))
    g.net_origins.clear();
  if (!g.holds("proc.run")) {
    g.every_program = false;
    g.proc_programs.clear();
  }
  return g;
}

std::string policy_origin(const std::string &origin, std::string *why) {
  // The network policy's own parse, so what is granted here is what SH11's net host allows.
  const std::optional<cvc::net::Origin> o = cvc::net::parse_origin_spec(origin, why);
  return o ? o->str() : std::string();
}

std::string signal_name(const std::string &spelled) {
  std::string s;
  for (unsigned char c : spelled)
    if (!std::isspace(c))
      s += static_cast<char>(std::toupper(c));
  if (!s.empty() && s.rfind("SIG", 0) != 0)
    s = "SIG" + s;
  return s;
}

std::string proc_entry(const std::string &entry) {
  std::string out;
  std::size_t i = 0;
  while (i < entry.size()) {
    while (i < entry.size() && std::isspace(static_cast<unsigned char>(entry[i])))
      ++i;
    std::size_t j = i;
    while (j < entry.size() && !std::isspace(static_cast<unsigned char>(entry[j])))
      ++j;
    if (j > i) {
      if (!out.empty())
        out += ' ';
      out.append(entry, i, j - i);
    }
    i = j;
  }
  return out;
}

std::string proc_entry_program(const std::string &entry) {
  const std::string e = proc_entry(entry);
  return e.substr(0, e.find(' '));
}

bool proc_entry_covers(const std::string &holder, const std::string &entry) {
  const std::string h = proc_entry(holder), e = proc_entry(entry);
  if (h.empty() || e.empty())
    return false;
  return h == e || (h.find(' ') == std::string::npos && proc_entry_program(e) == h);
}

} // namespace ariadne
} // namespace cvc

#ifndef CVC_ARIADNE_GRANTS_H
#define CVC_ARIADNE_GRANTS_H
// Asks and grants (docs/roadmap/ARIADNE_SHELL.md 4.5, docs/ARIADNE.md §5.7 and §6.3).
//
// A mounted document reaches nothing beyond its own scope unless it asks and the document that
// loads it grants it. It asks in its `requires:`, with the grant tokens below; the loading
// document grants with `grants:` on its `load:` or its `mounts:` slot. A token holds in the
// mounted document when it asked for it and was granted it, and (has? NAME) says which hold:
//
//   delegate.keys       its on_key: and keys: run for the keys it has the focus for
//   delegate.pointer    its on_pointer: runs for the pointer over its own windows
//   delegate.signals    its on_signal: runs for the signals passed on to it; a list
//                       ({delegate.signals: [SIGTERM, SIGHUP]} in grants:) limits which
//   delegate.stdin      it reads the stdin of the document that loads it, where that passes it on
//                       (stdio: {stdin: inherit}, mount_stdio.h; ARIADNE_STDIO.md 5.5)
//   extend.menubar      it may add items to the parent's menus (contributes: menus:)
//   extend.tray         its tray icons join the parent's tray
//   extend.context_menu it may add items to the parent's right-click menus (contributes:
//                       context_menus:)
//   extend.settings     its settings are a page of the parent's Settings window (SH18)
//   access.settings     it reads and writes the settings the parent shares (shares:), at
//                       host.settings.<name>; a list ({access.settings: [theme]}) limits which;
//   access.settings.read  ... reads only (a list of its own limits which it reads)
//   request.main_view   it may ask to be shown in the main view (SH6)
//   request.main_window it may ask the user to change the main window's look (SH18b)
//   request.open        it may ask its shell to open a document as the shell's own (SH14)
//   net.origin          it reaches the network origins it names in requires:
//                       ({name: net.origin, origins: [...]}) beyond its own (SH11)
//   proc.run            it runs the programs it names in requires: ({name: proc.run,
//                       programs: [...]}), of the host's lines (ARIADNE_STDIO.md 5.10); each
//                       entry a program (every one of the host's lines for it) or one line
//                       as the host writes it; a list ({proc.run: [git]}) limits which
//
// - A required token that is not granted refuses the mount, naming it; an optional one leaves
//   (has? ...) false. A token the document did not ask for is not given, whatever the parent
//   grants, except the defaults below, which every mount has had: its tray icons and its own
//   Settings page.
// - Alone, the outermost document holds every delegate.* and extend.* token (what it would
//   delegate or extend is its own), net.origin for every origin (the launcher's allowlist
//   decides) and proc.run for every program (the host's --proc-* lines decide); it holds no
//   access.* or request.* token.
// - With no grants:, a mount is granted the defaults, [extend.tray, extend.settings]; `deny:`
//   takes tokens away, and `grants: []` gives nothing. A mounts: slot's grants: is the most any
//   of its applications may get, and an entry's own `grants` picks from it. A mount grants its own
//   mounts only what it holds itself, so a grant never widens down the tree. The outermost
//   document passes on every token it grants, request.* and access.* included: it is the one that
//   answers them.
// - A mounts: slot may put tokens to the user instead: `grants: { grant: [...], ask: [...] }`.
//   An asked token the document asks for is held once the user allows it (the Runtime adds it to
//   what it grants); until then it is `asking`, and a required one holds the application back
//   (`waiting`) rather than refusing it.
//
// Pure functions over plain data: the loader works out a static load:'s grants, the Runtime a
// mounts: entry's, and both hand the result to the mount (Widget::grants).

#include <cvc/ariadne/keys.h>
#include <cvc/ariadne/widget.h> // HostRequirement
#include <set>
#include <span>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// One grant token and what it means: `meaning` for an author (ari check, the docs), `words` for a
// user deciding whether to grant it (the sheet, SH14).
struct GrantToken {
  const char *name;
  const char *meaning;
  const char *words;
};

// Every grant token, in documentation order (constant data).
std::span<const GrantToken> grant_tokens();

// Is `name` a grant token (answered from a mount's grants, not from the host)?
bool is_grant_token(const std::string &name);

// The tokens granted when the loading document names none: extend.tray, extend.settings.
std::vector<std::string> default_grants();

// Does the outermost document, running alone, hold `name`? Every delegate.* and extend.* token,
// net.origin and proc.run; no access.* or request.* token.
bool held_alone(const std::string &name);

// What a loading document grants a mount: tokens, and for two of them what they cover.
struct GrantSet {
  std::set<std::string> tokens;
  // delegate.signals covers every signal, or only `signals` (POSIX names: SIGINT, SIGTERM, ...).
  bool every_signal = true;
  std::vector<std::string> signals;
  // net.origin covers every origin the document asks for, or only `origins` (policy origins,
  // scheme://host[:port]).
  bool every_origin = true;
  std::vector<std::string> origins;
  // access.settings covers every name the granting document shares, or only `settings` (its
  // shares: names); access.settings.read, likewise `read_settings`.
  bool every_setting = true;
  std::vector<std::string> settings;
  bool every_read_setting = true;
  std::vector<std::string> read_settings;
  // proc.run covers every program the document asks for, or only `programs` (entries: a program,
  // or one of the host's lines, as proc_entry writes it).
  bool every_program = true;
  std::vector<std::string> programs;
  // ARIADNE_SHELL.md 4.5 the tokens a mounts: slot puts to the user (`grants: { ask: [...] }`):
  // not granted until the user allows them.
  std::set<std::string> ask;

  bool has(const std::string &token) const { return tokens.count(token) != 0; }
  bool asks(const std::string &token) const { return ask.count(token) != 0; }
  bool covers_signal(const std::string &signal) const;
  bool covers_origin(const std::string &origin) const;
  bool covers_setting(const std::string &name) const;      // access.settings
  bool covers_read_setting(const std::string &name) const; // access.settings.read
  bool covers_program(const std::string &entry) const;     // proc.run (proc_entry_covers)
  bool operator==(const GrantSet &) const = default;
};

// A `grants:` list, an item at a time, as the loader reads one from a document and the Runtime
// from a mounts: entry: a token, or a token with what it covers ({delegate.signals: [SIGTERM]},
// {net.origin: [https://api.example.org]}, {access.settings: [theme]}). A bare token covers
// everything; a list limits it.
class GrantBuilder {
public:
  // Add one item: "" when it was added, else why not (not a grant token; a list on a token that
  // takes none; an origin that is not an http(s) origin, which is left out).
  std::string add(const std::string &token, const std::vector<std::string> *covers = nullptr);
  // Put one token to the user (a mounts: slot's `grants: { ask: [...] }`): "" when it was added,
  // else why not (not a grant token). An asked token covers everything the document asks for.
  std::string ask(const std::string &token);
  GrantSet take() const;

private:
  GrantSet g_;
  bool bare_signals_ = false, listed_signals_ = false;
  bool bare_origins_ = false, listed_origins_ = false;
  bool bare_settings_ = false, listed_settings_ = false;
  bool bare_read_settings_ = false, listed_read_settings_ = false;
  bool bare_programs_ = false, listed_programs_ = false;
};

// The defaults (default_grants()), as a GrantSet.
GrantSet default_grant_set();

// `granted` minus every token in `deny`, granted or asked.
GrantSet deny_tokens(GrantSet granted, const std::vector<std::string> &deny);

// `granted` narrowed to `pick` (an entry's own grants, picked from its slot's): the tokens in
// both, and the asked tokens in both. A token in `pick` the slot does not grant is left out.
GrantSet pick_tokens(GrantSet granted, const std::vector<std::string> &pick);

// `granted` with the user's answers to its asked tokens (ARIADNE_SHELL.md 4.5): an allowed one is
// granted, a denied one is neither granted nor asked any more, an unanswered one stays asked.
GrantSet answer_asks(GrantSet granted, const std::set<std::string> &allowed,
                     const std::set<std::string> &denied);

// One mounted document's asks and grants, worked out where it is mounted, and what it may run
// for them. Carried on its mount (Widget::grants).
struct MountGrants {
  // What the loading document grants it, bounded by what that document holds (bound_grants).
  GrantSet granted;
  // What it holds: the tokens it asked for and was granted, and the defaults it was granted.
  // (has? NAME) answers true for these.
  std::set<std::string> held;
  // delegate.signals, when held: the signals it takes, every one or these.
  bool every_signal = true;
  std::vector<std::string> signals;
  // net.origin, when held: the origins it reaches beyond its principal's default, policy origins
  // in the order it asked for them. SH11's ScopePrincipal::net_origins.
  std::vector<std::string> net_origins;
  // proc.run, when held: the entries it may run (ARIADNE_STDIO.md 5.10), in the order it asked for
  // them, of the host's lines; or, with `every_program`, whatever the document that loads it may
  // run (a bare ask of a bare grant).
  bool every_program = false;
  std::vector<std::string> proc_programs;
  // What it requires and was not granted, each named for the refusal ("delegate.keys", or
  // "net.origin https://api.example.org"). Not empty: the mount is refused.
  std::vector<std::string> refused;
  // access.settings, when held: the shared names it writes, every one or these; and the ones it
  // reads with access.settings.read (held through an access.settings grant: the same names).
  bool every_setting = true;
  std::vector<std::string> settings;
  bool every_read_setting = true;
  std::vector<std::string> read_settings;
  // ARIADNE_SHELL.md 4.5 what it asks for that its slot puts to the user and the user has not
  // answered yet, in the order it asks; `waiting` the required ones among them, which hold it back
  // until the user answers (not empty: it does not run yet).
  std::vector<std::string> asking;
  std::vector<std::string> waiting;

  // Its input and signals (docs/ARIADNE.md §6.3), kept when it holds the token for them.
  std::string on_key;
  std::string on_pointer;
  std::string on_signal;
  std::vector<KeyBinding> keys; // its keys: block; its keys live at <its sub-prefix>.keys.<id>
  // ... as written, held or not (ARIADNE_SHELL.md 4.7, SH19c): a menu item's key: shows its key
  // from here, dimmed when it does not hold delegate.keys (`keys` is then empty).
  std::vector<KeyBinding> declared_keys;

  bool holds(const std::string &token) const { return held.count(token) != 0; }
  bool takes_signal(const std::string &signal) const;
  // A shared setting it writes (access.settings, covering `name`), and one it reaches at all
  // (that, or access.settings.read covering it).
  bool writes_setting(const std::string &name) const;
  bool reaches_setting(const std::string &name) const;
};

// `granted` bounded by `parent`, what the loading document holds: a token it does not hold is not
// passed on, delegate.signals covers no signal it does not take, and net.origin no origin it does
// not reach. Null `parent` (the outermost document, running alone) passes on all of `granted`,
// request.* and access.* included: it is the document that answers them. What it asks the user
// for (GrantSet::ask) is bounded the same way.
GrantSet bound_grants(GrantSet granted, const MountGrants *parent);

// A mount's grants from what it is granted (already bounded) and what it asks for (its
// requires:): held, signals, net_origins, settings, refused, asking and waiting. The input fields
// are left empty.
MountGrants hold_grants(const GrantSet &granted, const std::vector<HostRequirement> &asks);

// ARIADNE_SHELL.md 4.5 `g` with the tokens the user withdrew taken off (Permissions...): not
// held, and what they let it run gone with them (its on_key: and keys: with delegate.keys, its
// on_pointer: with delegate.pointer, its on_signal: with delegate.signals, its origins with
// net.origin). Withdrawing access.settings leaves access.settings.read held when it asked for that
// too.
MountGrants withdraw_tokens(MountGrants g, const std::set<std::string> &withdrawn);

// An origin as a network policy writes it (cvc::net::parse_origin_spec(origin)->str()):
// scheme://host[:port], scheme and host lower case, a default port (80 for http, 443 for https)
// left out. "" when `origin` is not one, with `why` saying why: not http(s), a path after it ("is
// a URL, not an origin"), a malformed host or port. SH11's net host reads net_origins with the same
// parse, so an origin it would refuse is refused here, at grant time, instead.
std::string policy_origin(const std::string &origin, std::string *why = nullptr);

// A signal's POSIX name from how a document may spell it: "SIGTERM", "sigterm" or "TERM" all
// give "SIGTERM".
std::string signal_name(const std::string &spelled);

// proc.run's entries (ARIADNE_STDIO.md 5.10): `entry`'s words with one space between them, as the
// host writes a line (ProcLine::text); its first word, the program as a document names it; and
// whether `holder` covers `entry`: the same line, or `holder` is a bare program and `entry` one of
// its lines (or that program). An empty entry is covered by nothing.
std::string proc_entry(const std::string &entry);
std::string proc_entry_program(const std::string &entry);
bool proc_entry_covers(const std::string &holder, const std::string &entry);

} // namespace ariadne
} // namespace cvc

#endif // CVC_ARIADNE_GRANTS_H

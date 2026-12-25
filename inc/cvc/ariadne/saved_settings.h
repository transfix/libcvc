// Ariadne: a document's settings kept across runs (docs/roadmap/ARIADNE_SHELL.md 4.13, SH16).
//
// A document names what it keeps in its top-level `saved:` block (the shell keeps
// `shell.settings`). For the run those keys live in the state tree, as every setting does; this
// file is how they outlive it:
//
// - SavedSettings is what is kept, as data: the leaves under the saved keys, and, for each
//   application the document ran, its record under its principal and its document: its
//   remembered answers (`<prefix>.ariadne.grants.<key>`, while its Remember is set), its budget
//   (`<entry>.budget.*`), the values its settings pages bind (ARIADNE_SHELL.md 4.14) and the
//   leaves under its own saved: keys (transfix/libcvc#2030).
// - write_saved_settings / parse_saved_settings turn it into text and back (JSON, one format for
//   every store).
// - A SettingsStore keeps the text under a name: natively a file in the user's config directory
//   beside the credential store, owner-only and replaced whole, refused when another user owns it
//   or others can write it (file_settings_store); in the browser the page's localStorage
//   (browser_settings_store).
//
// AppRuntime::set_settings_store turns it on for a host; ari run and arigl do, unless
// --no-saved-settings. Nothing here is a static: each AppRuntime keeps its own.
#pragma once

#include <cstddef>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace cvc {
namespace ariadne {

// One application's record, found again by who it runs as and what it runs.
struct SavedApp {
  std::string principal; // local, file:<dir> or remote:<origin> (4.12)
  std::string uri;       // its document, as its entry named it, made absolute
  // Its answers (4.5): every leaf under <prefix>.ariadne.grants.<key> (allowed, denied, remember,
  // and what is kept beside them: the sheet's consent, SH14), kept only while remember is set.
  std::map<std::string, std::string> answers;
  std::map<std::string, std::string> budget; // steps, time, memory (4.11)
  // Its settings pages' values (4.14): each leaf under a key a page binds or edits, relative to
  // its scope (settings.hud).
  std::map<std::string, std::string> values;
  // Its own saved: keys' leaves (transfix/libcvc#2030), relative to its scope (favorites.0), as an
  // outermost document's are relative to its prefix.
  std::map<std::string, std::string> leaves;
  bool empty() const {
    return answers.empty() && budget.empty() && values.empty() && leaves.empty();
  }
  bool operator==(const SavedApp &) const = default;
};

struct SavedSettings {
  // The saved: keys' leaves, relative to the document's prefix (shell.settings.main_window.show).
  std::map<std::string, std::string> leaves;
  std::vector<SavedApp> apps; // in the order they were first kept
  // The record for (principal, uri), or null.
  SavedApp *app(const std::string &principal, const std::string &uri);
  const SavedApp *app(const std::string &principal, const std::string &uri) const;
  bool operator==(const SavedSettings &) const = default;
};

// The text kept for `s`: JSON, {"format": "cvc-saved-settings/1", "leaves": {...}, "apps": [...]},
// keys sorted, so the same settings always write the same text.
std::string write_saved_settings(const SavedSettings &s);
// Read it back. False, with why, for text that is not this format; a key that is not a plain
// state path (saved_key_ok) or a value that is not a string is left out, and said in why.
bool parse_saved_settings(const std::string &text, SavedSettings &out, std::string *why = nullptr);
// A key a saved file may name: a relative state path of segments of [A-Za-z0-9_-], joined by '.',
// none empty. Nothing else is written back into the tree.
bool saved_key_ok(const std::string &key);

// What is kept stays small, so no application can make the file too large to be read again: a
// value longer than kSavedValueMax is not kept, and a text longer than kSavedTextMax is not written
// (the last one stays). A store refuses to read more than kSavedReadMax.
inline constexpr std::size_t kSavedValueMax = 64u * 1024u;
inline constexpr std::size_t kSavedTextMax = 1024u * 1024u;
inline constexpr std::size_t kSavedReadMax = 4u * 1024u * 1024u;
// ... and an application's own saved: leaves (SavedApp::leaves), their keys and values together,
// are kept up to kSavedAppMax: past it, the last that fit stay, so no mounted application can
// stop the document that mounts it from keeping its own settings.
inline constexpr std::size_t kSavedAppMax = 256u * 1024u;

// Where the text is kept, under a name (the document's: its meta.name).
class SettingsStore {
public:
  virtual ~SettingsStore() = default;
  // The text kept under `name`. nullopt when there is none, or when what is there is refused
  // (then `error` says why: a file another user owns or others can write).
  virtual std::optional<std::string> read(const std::string &name, std::string *error) = 0;
  // Keep `text` under `name`, replacing what was there in one step.
  virtual bool write(const std::string &name, const std::string &text, std::string *error) = 0;
  // Where `name` is kept, for messages (a path, or "localStorage['...']").
  virtual std::string where(const std::string &name) const = 0;
};

// A name as a store keeps it: [A-Za-z0-9_.-] kept, anything else '_', "settings" when empty.
std::string settings_name(const std::string &name);

// The directory the file store keeps files in by default: <config dir>/shell, where the config
// dir is %LOCALAPPDATA%\cvc on Windows, else $XDG_CONFIG_HOME/cvc or ~/.config/cvc (the
// credential store's, ARIADNE.md §10.3). Empty when none can be named, and in a browser.
std::string default_settings_dir();

// Natively: <dir>/<name>.settings (dir "" = default_settings_dir()). Written as the credential
// file is (a temporary file beside it, owner-only, renamed over it). A file another user owns, or
// that others can write, is refused: on POSIX by its owner and mode, on Windows by its owner and
// its access list. Null when no directory can be named.
std::shared_ptr<SettingsStore> file_settings_store(std::string dir = std::string());

// In the browser: the page's localStorage, key "cvc.settings.<name>", for the page's origin. It
// lasts as long as the user keeps the site's data. Null outside Emscripten.
std::shared_ptr<SettingsStore> browser_settings_store();

// The host's: the browser's in a browser build, else the file store in `dir`.
std::shared_ptr<SettingsStore> default_settings_store(std::string dir = std::string());

// Kept in memory, for tests and hosts that keep nothing on disk: two AppRuntimes given the same
// one see each other's text, as two runs see one file.
std::shared_ptr<SettingsStore> memory_settings_store();

} // namespace ariadne
} // namespace cvc

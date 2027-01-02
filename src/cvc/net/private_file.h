// cvc::net — files that hold a user's secrets (the credential store, the E2EE store): where they
// go, how they are written, and the check made before one is read. Private to src/cvc/net.
#ifndef CVC_NET_PRIVATE_FILE_H
#define CVC_NET_PRIVATE_FILE_H

#include <filesystem>
#include <string>

namespace cvc {
namespace net {
namespace private_file {

// The user's config directory for cvc, as device keys find it (state_device_key.cpp):
// %LOCALAPPDATA%\cvc on Windows, else $XDG_CONFIG_HOME/cvc or ~/.config/cvc. Empty when none can
// be named, and always in a browser.
std::filesystem::path config_dir();

// Write `text` to `path`, replacing it in one step, owner-only: a temporary file beside it
// (0600 on POSIX, synced) renamed over it, and a missing directory made 0700. `what` names the
// file in an error ("the credential store"). `sync` false skips the sync, and on Windows the
// write-through of the rename: the file is still replaced in one step, but a crash soon after can
// lose the new text. For a test's temporary file: a busy machine's disk can hold one sync up for
// over a minute.
bool write(const std::filesystem::path &path, const std::string &text, const std::string &what,
           std::string *error, bool sync = true);

// Before reading `path` (which exists): on POSIX it must be the user's own and open to nobody
// else. Always true on Windows, where it lives in the user's profile.
bool check_owner_only(const std::filesystem::path &path, const std::string &what,
                      std::string *error);

// Before reading `path` (which exists) when what it holds decides what is trusted, not what is
// secret (the shell's saved settings, ARIADNE_SHELL.md 4.13): it must be the user's own, and
// nobody else may write it. On POSIX its owner is the user and neither its group nor others may
// write it. On Windows its owner is the user (or the Administrators group or SYSTEM, which own
// what an elevated process makes), and its access list lets nobody else write it. Always true in
// a browser.
bool check_writable_by_owner_only(const std::filesystem::path &path, const std::string &what,
                                  std::string *error);

// Before reading a secret at `path` (which exists) that may live anywhere, not only in the
// user's profile (ari's move token, ARIADNE_SHELL_SH17.md 4.15): on POSIX, check_owner_only; on
// Windows its owner is the user (or Administrators or SYSTEM, as above) and its access list lets
// nobody else read it, or change who may. Always true in a browser.
bool check_readable_by_owner_only(const std::filesystem::path &path, const std::string &what,
                                  std::string *error);

// Make `path` holding `text`, owner-only from the moment it exists, and only if it is not there:
// on POSIX opened O_CREAT | O_EXCL | O_NOFOLLOW at 0600; on Windows CREATE_NEW with an access list
// of its own, nothing inherited, for the user and SYSTEM. A missing directory is made (0700 on
// POSIX). False with `*existed` set when the file was already there (another process made it
// first: read that one).
bool create_new(const std::filesystem::path &path, const std::string &text, const std::string &what,
                std::string *error, bool *existed);

} // namespace private_file
} // namespace net
} // namespace cvc

#endif // CVC_NET_PRIVATE_FILE_H

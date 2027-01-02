// cvc::net — files that hold a user's secrets. See private_file.h.

#include "private_file.h"

#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <system_error>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// windows.h first
#include <aclapi.h>
#include <sddl.h>
#elif !defined(__EMSCRIPTEN__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cvc {
namespace net {
namespace private_file {

namespace fs = std::filesystem;

namespace {
bool fail(std::string *error, std::string message) {
  if (error)
    *error = std::move(message);
  return false;
}
} // namespace

fs::path config_dir() {
#if defined(__EMSCRIPTEN__)
  return {};
#elif defined(_WIN32)
  if (const wchar_t *dir = ::_wgetenv(L"LOCALAPPDATA"); dir != nullptr && *dir != L'\0')
    return fs::path(dir) / L"cvc";
  return {};
#else
  if (const char *xdg = std::getenv("XDG_CONFIG_HOME"); xdg != nullptr && *xdg != '\0')
    return fs::path(xdg) / "cvc";
  if (const char *home = std::getenv("HOME"); home != nullptr && *home != '\0')
    return fs::path(home) / ".config" / "cvc";
  return {};
#endif
}

bool write(const fs::path &path, const std::string &text, const std::string &what,
           std::string *error, bool sync) {
#if defined(__EMSCRIPTEN__)
  (void)path;
  (void)text;
  (void)sync;
  return fail(error, what + " cannot be written in a browser");
#else
  std::error_code ec;
  const fs::path dir = path.parent_path();
  if (!dir.empty() && !fs::exists(dir, ec)) {
    fs::create_directories(dir, ec);
#if !defined(_WIN32) && !defined(__wasi__)
    ::chmod(dir.c_str(), 0700); // ours, so nobody else lists it
#endif
  }
#if defined(_WIN32)
  fs::path tmp = path;
  tmp += L".tmp." + std::to_wstring(::GetCurrentProcessId());
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    out << text;
    if (!out.flush()) {
      fs::remove(tmp, ec);
      return fail(error, "could not write " + what + " '" + path.string() + "'");
    }
  }
  if (::MoveFileExW(tmp.c_str(), path.c_str(),
                    MOVEFILE_REPLACE_EXISTING | (sync ? MOVEFILE_WRITE_THROUGH : 0)) == 0) {
    fs::remove(tmp, ec);
    return fail(error, "could not replace " + what + " '" + path.string() + "'");
  }
  return true;
#else
#if defined(__wasi__)
  // wasip1: one process (no pid to tell writers apart) and no permission bits; who may read the
  // file is the host's, through the directory it preopened.
  const std::string tmp = path.string() + ".tmp";
#else
  const std::string tmp = path.string() + ".tmp." + std::to_string(::getpid());
#endif
  ::unlink(tmp.c_str());
  const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_EXCL, 0600);
  if (fd < 0)
    return fail(error, "could not write " + what + " '" + path.string() + "'");
#if defined(__wasi__)
  bool ok = true;
#else
  bool ok = ::fchmod(fd, 0600) == 0; // whatever the umask
#endif
  ok = ok && ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  ok = ok && (!sync || ::fsync(fd) == 0);
  ok = ::close(fd) == 0 && ok;
  ok = ok && ::rename(tmp.c_str(), path.c_str()) == 0;
  if (!ok) {
    ::unlink(tmp.c_str());
    return fail(error, "could not write " + what + " '" + path.string() + "'");
  }
  return true;
#endif
#endif
}

bool check_owner_only(const fs::path &path, const std::string &what, std::string *error) {
#if defined(_WIN32) || defined(__EMSCRIPTEN__) || defined(__wasi__) // wasip1: no users, no modes
  (void)path;
  (void)what;
  (void)error;
  return true;
#else
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0)
    return fail(error, "cannot read " + what + " '" + path.string() + "'");
  if (st.st_uid != ::geteuid())
    return fail(error, what + " '" + path.string() + "' belongs to another user");
  if ((st.st_mode & 077) != 0)
    return fail(error, what + " '" + path.string() +
                           "' is open to other users; it must be owner-only (chmod 600)");
  return true;
#endif
}

#if defined(_WIN32)
namespace {
// The well-known SID `kind` in `buf`; false when Windows cannot make it.
bool well_known(WELL_KNOWN_SID_TYPE kind, BYTE (&buf)[SECURITY_MAX_SID_SIZE]) {
  DWORD n = sizeof buf;
  return ::CreateWellKnownSid(kind, nullptr, buf, &n) != 0;
}
std::string sid_text(PSID sid) {
  LPSTR s = nullptr;
  if (!::ConvertSidToStringSidA(sid, &s) || s == nullptr)
    return "another account";
  std::string out = s;
  ::LocalFree(s);
  return out;
}
// The user this process runs as (a TOKEN_USER in `buf`); null when Windows cannot say.
PSID current_user(std::vector<BYTE> &buf) {
  HANDLE token = nullptr;
  if (!::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token))
    return nullptr;
  DWORD n = 0;
  ::GetTokenInformation(token, TokenUser, nullptr, 0, &n);
  buf.resize(n);
  const bool ok = n > 0 && ::GetTokenInformation(token, TokenUser, buf.data(), n, &n);
  ::CloseHandle(token);
  return ok ? reinterpret_cast<TOKEN_USER *>(buf.data())->User.Sid : nullptr;
}
// `path` is the user's own (or the Administrators group's or SYSTEM's, which own what an elevated
// process makes), and its access list grants none of `mask` to another account: what may be
// `verb` ("read", "written") by the user, SYSTEM and Administrators alone.
bool only_ours(const fs::path &path, const std::string &what, std::string *error, ACCESS_MASK mask,
               const char *verb) {
  PSID owner = nullptr;
  PACL dacl = nullptr;
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (::GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT,
                              OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner,
                              nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS)
    return fail(error, std::string("cannot read who may ") + (verb[0] == 'r' ? "read " : "write ") +
                           what + " '" + path.string() + "'");
  struct Free {
    PSECURITY_DESCRIPTOR p;
    ~Free() { ::LocalFree(p); }
  } free_sd{sd};
  std::vector<BYTE> user;
  const PSID me = current_user(user);
  if (me == nullptr)
    return fail(error, "cannot tell who this process runs as, to check " + what);
  BYTE system[SECURITY_MAX_SID_SIZE], admins[SECURITY_MAX_SID_SIZE],
      owner_rights[SECURITY_MAX_SID_SIZE];
  const bool have_system = well_known(WinLocalSystemSid, system);
  const bool have_admins = well_known(WinBuiltinAdministratorsSid, admins);
  const bool have_owner_rights = well_known(WinCreatorOwnerRightsSid, owner_rights);
  const auto trusted = [&](PSID sid) {
    return ::EqualSid(sid, me) || (have_system && ::EqualSid(sid, system)) ||
           (have_admins && ::EqualSid(sid, admins));
  };
  if (owner == nullptr || !trusted(owner))
    return fail(error, what + " '" + path.string() + "' belongs to another user (" +
                           (owner ? sid_text(owner) : std::string("no owner")) + ")");
  if (dacl == nullptr) // a null access list lets everyone do anything
    return fail(error, what + " '" + path.string() + "' may be " + verb + " by every user");
  for (DWORD i = 0; i < dacl->AceCount; ++i) {
    void *ace = nullptr;
    if (!::GetAce(dacl, i, &ace) || ace == nullptr)
      continue;
    const ACE_HEADER *h = static_cast<const ACE_HEADER *>(ace);
    if ((h->AceFlags & INHERIT_ONLY_ACE) != 0)
      continue; // for what is made inside it, not for it
    if (h->AceType != ACCESS_ALLOWED_ACE_TYPE && h->AceType != ACCESS_ALLOWED_CALLBACK_ACE_TYPE)
      continue; // a deny entry takes access away; object entries are for directory services
    const ACCESS_ALLOWED_ACE *a = static_cast<const ACCESS_ALLOWED_ACE *>(ace);
    if ((a->Mask & mask) == 0)
      continue;
    const PSID sid = const_cast<DWORD *>(&a->SidStart);
    if (trusted(sid) || (have_owner_rights && ::EqualSid(sid, owner_rights)))
      continue;
    return fail(error, what + " '" + path.string() + "' may be " + verb + " by another account (" +
                           sid_text(sid) + "); it must be the user's own");
  }
  return true;
}
} // namespace
#endif

bool check_writable_by_owner_only(const fs::path &path, const std::string &what,
                                  std::string *error) {
#if defined(__EMSCRIPTEN__) || defined(__wasi__) // wasip1: no users, no modes
  (void)path;
  (void)what;
  (void)error;
  return true;
#elif defined(_WIN32)
  constexpr ACCESS_MASK kWrites =
      FILE_WRITE_DATA | FILE_APPEND_DATA | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL;
  return only_ours(path, what, error, kWrites, "written");
#else
  struct stat st {};
  if (::stat(path.c_str(), &st) != 0)
    return fail(error, "cannot read " + what + " '" + path.string() + "'");
  if (st.st_uid != ::geteuid())
    return fail(error, what + " '" + path.string() + "' belongs to another user");
  if ((st.st_mode & 022) != 0)
    return fail(error,
                what + " '" + path.string() +
                    "' may be written by other users; it must be the user's own (chmod 600)");
  return true;
#endif
}

bool check_readable_by_owner_only(const fs::path &path, const std::string &what,
                                  std::string *error) {
#if defined(__EMSCRIPTEN__) || defined(__wasi__) // wasip1: no users, no modes
  (void)path;
  (void)what;
  (void)error;
  return true;
#elif defined(_WIN32)
  // WRITE_DAC and WRITE_OWNER too: who may change the access list may grant itself the rest.
  constexpr ACCESS_MASK kReads =
      FILE_READ_DATA | GENERIC_READ | GENERIC_ALL | WRITE_DAC | WRITE_OWNER;
  return only_ours(path, what, error, kReads, "read");
#else
  return check_owner_only(path, what, error);
#endif
}

bool create_new(const fs::path &path, const std::string &text, const std::string &what,
                std::string *error, bool *existed) {
  if (existed)
    *existed = false;
  std::error_code ec;
  const fs::path dir = path.parent_path();
  if (!dir.empty() && !fs::exists(dir, ec)) {
    fs::create_directories(dir, ec);
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__) && !defined(__wasi__)
    ::chmod(dir.c_str(), 0700); // ours, so nobody else lists it
#endif
  }
#if defined(__EMSCRIPTEN__) || defined(__wasi__) // no users, no modes
  if (fs::exists(path, ec)) {
    if (existed)
      *existed = true;
    return fail(error, what + " '" + path.string() + "' is already there");
  }
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out << text;
  if (!out.flush())
    return fail(error, "could not write " + what + " '" + path.string() + "'");
  return true;
#elif defined(_WIN32)
  // Its own access list from the start, nothing inherited (P): the user and SYSTEM, full control.
  std::vector<BYTE> user;
  const PSID me = current_user(user);
  LPWSTR me_text = nullptr;
  if (me == nullptr || !::ConvertSidToStringSidW(me, &me_text) || me_text == nullptr)
    return fail(error, "cannot tell who this process runs as, to write " + what);
  const std::wstring sddl = L"D:P(A;;FA;;;" + std::wstring(me_text) + L")(A;;FA;;;SY)";
  ::LocalFree(me_text);
  PSECURITY_DESCRIPTOR sd = nullptr;
  if (!::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1, &sd,
                                                              nullptr))
    return fail(error, "could not make an access list for " + what);
  SECURITY_ATTRIBUTES sa{sizeof(sa), sd, FALSE};
  const HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, &sa, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
  const DWORD made = ::GetLastError();
  ::LocalFree(sd);
  if (h == INVALID_HANDLE_VALUE) {
    if (made == ERROR_FILE_EXISTS && existed)
      *existed = true;
    return fail(error, made == ERROR_FILE_EXISTS
                           ? what + " '" + path.string() + "' is already there"
                           : "could not write " + what + " '" + path.string() + "'");
  }
  DWORD wrote = 0;
  bool ok = ::WriteFile(h, text.data(), static_cast<DWORD>(text.size()), &wrote, nullptr) != 0 &&
            wrote == text.size();
  ok = ::FlushFileBuffers(h) != 0 && ok;
  ok = ::CloseHandle(h) != 0 && ok;
  if (!ok) {
    ::DeleteFileW(path.c_str());
    return fail(error, "could not write " + what + " '" + path.string() + "'");
  }
  return true;
#else
  // 0600 from the moment it exists (the umask can only take bits away), and never through a link.
  const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    const bool there = errno == EEXIST;
    if (there && existed)
      *existed = true;
    return fail(error, there ? what + " '" + path.string() + "' is already there"
                             : "could not write " + what + " '" + path.string() + "'");
  }
  bool ok = ::fchmod(fd, 0600) == 0;
  ok = ok && ::write(fd, text.data(), text.size()) == static_cast<ssize_t>(text.size());
  ok = ok && ::fsync(fd) == 0;
  ok = ::close(fd) == 0 && ok;
  if (!ok) {
    ::unlink(path.c_str());
    return fail(error, "could not write " + what + " '" + path.string() + "'");
  }
  return true;
#endif
}

} // namespace private_file
} // namespace net
} // namespace cvc

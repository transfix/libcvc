// fd_is_terminal (builtins.h): whether print's, eprint's or an edge's stream is a terminal. Its
// own file, so <windows.h> reaches no other code.

#include <cvc/state/state_exec/builtins.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace cvc::state_exec {

bool fd_is_terminal(int fd) {
#if defined(_WIN32)
  // _isatty is true for any character device, NUL included (design 6.5): a terminal is a console
  // handle, which GetConsoleMode accepts.
  if (_isatty(fd) == 0)
    return false;
  const intptr_t os = _get_osfhandle(fd);
  if (os == -1 || os == -2)
    return false;
  const HANDLE h = reinterpret_cast<HANDLE>(os);
  if (GetFileType(h) != FILE_TYPE_CHAR)
    return false;
  DWORD mode = 0;
  return GetConsoleMode(h, &mode) != 0;
#else
  return isatty(fd) != 0;
#endif
}

} // namespace cvc::state_exec

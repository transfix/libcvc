// Run one of a test program's own cases in a process with a console of its own (Windows), so a
// case can type into it, read what it shows and raise its Ctrl-C, and none of that reaches the
// console the tests run in. CREATE_NO_WINDOW: the console is real, and nothing appears on the
// desktop or needs one (a CI runner's service session).
#pragma once

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <gtest/gtest.h>
#include <string>
#include <vector>
#include <windows.h>

namespace own_console {

// Whether this process is the child run() started: the case then does its work.
inline bool here() {
  char v[4] = "";
  return GetEnvironmentVariableA("CVC_TEST_OWN_CONSOLE", v, sizeof v) > 0;
}

// Run this program's case `filter` in a process with its own console, its output on this test's
// stderr. Its exit code: 0 when the case passed there; 9001 when it didn't start, 9002 when it
// ran past `seconds` (it is ended).
inline int run(const std::string &filter, unsigned seconds = 120) {
  char exe[MAX_PATH] = "";
  GetModuleFileNameA(nullptr, exe, MAX_PATH);
  std::string command = "\"" + std::string(exe) + "\" --gtest_filter=" + filter;
  std::vector<char> line(command.begin(), command.end());
  line.push_back('\0');
  // Its output and errors come here, through a handle of its own; its console is its CONIN$ and
  // CONOUT$, which the case opens.
  SECURITY_ATTRIBUTES inherit{sizeof inherit, nullptr, TRUE};
  HANDLE out = INVALID_HANDLE_VALUE;
  DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_ERROR_HANDLE), GetCurrentProcess(), &out, 0,
                  TRUE, DUPLICATE_SAME_ACCESS);
  HANDLE none = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                            OPEN_EXISTING, 0, nullptr);
  STARTUPINFOA start{};
  start.cb = sizeof start;
  start.dwFlags = STARTF_USESTDHANDLES;
  start.hStdInput = none;
  start.hStdOutput = out;
  start.hStdError = out;
  PROCESS_INFORMATION made{};
  SetEnvironmentVariableA("CVC_TEST_OWN_CONSOLE", "1");
  const BOOL ok = CreateProcessA(exe, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
                                 nullptr, nullptr, &start, &made);
  SetEnvironmentVariableA("CVC_TEST_OWN_CONSOLE", nullptr);
  if (out != INVALID_HANDLE_VALUE)
    CloseHandle(out);
  if (none != INVALID_HANDLE_VALUE)
    CloseHandle(none);
  if (!ok)
    return 9001;
  DWORD code = 9002;
  if (WaitForSingleObject(made.hProcess, seconds * 1000) == WAIT_OBJECT_0)
    GetExitCodeProcess(made.hProcess, &code);
  else
    TerminateProcess(made.hProcess, 9002);
  CloseHandle(made.hThread);
  CloseHandle(made.hProcess);
  return static_cast<int>(code);
}

} // namespace own_console

// The start of a case that needs its own console: in the test's process, run it in one and
// report how that went.
#define RUN_IN_OWN_CONSOLE()                                                                       \
  if (!own_console::here()) {                                                                      \
    const ::testing::TestInfo *own = ::testing::UnitTest::GetInstance()->current_test_info();      \
    EXPECT_EQ(own_console::run(std::string(own->test_suite_name()) + "." + own->name()), 0)        \
        << "in a process with its own console";                                                    \
    return;                                                                                        \
  }                                                                                                \
  static_assert(true, "")

#endif // _WIN32

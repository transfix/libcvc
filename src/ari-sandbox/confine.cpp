/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The OS sandbox, ari-sandbox's side (docs/roadmap/ARIADNE_SHELL_SH17.md 4.7, SH17e): see
// confine.h.

#include "confine.h"

#include <random>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
// clang-format off: winsock2.h goes before windows.h
#if defined(CVC_SH17_PROBES)
#include <winsock2.h>
#endif
#include <windows.h>
// clang-format on
#else
#include <cerrno>
#include <cstring>
#if defined(CVC_SH17_PROBES)
#include <arpa/inet.h>
#include <csignal>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif
#endif

#if defined(CVC_SH17_PROBES)
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <vector>
#endif

namespace ari_sandbox {

void warm_up_platform() {
  std::random_device rd; // the CRT's random source, loaded on its first use
  (void)rd();
}

bool confine_self(std::string &why) {
#if defined(_WIN32)
  // Its first thread ran the loader and the warm-up impersonating the shell's restricted token at
  // low integrity (sandbox_confine.h). From here on it has only its own: the lockdown token.
  if (!RevertToSelf()) {
    why = "it could not stop impersonating (error " + std::to_string(GetLastError()) + ")";
    return false;
  }
  // The registry's predefined keys the system opened and cached while it impersonated, closed:
  // its token may not open them again (Chromium's FlushCachedRegHandles).
  for (HKEY k : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE, HKEY_CLASSES_ROOT, HKEY_USERS})
    RegCloseKey(k);
  RegDisablePredefinedCache();
  return true;
#else
  (void)why;
  return true;
#endif
}

#if defined(CVC_SH17_PROBES)
namespace {

std::string denied(const std::string &why) { return "denied: " + why; }
std::string allowed(const std::string &what) { return "allowed: " + what; }

#if defined(_WIN32)
std::string error_text(DWORD e) { return "error " + std::to_string(e); }
#else
std::string errno_text(int e) {
  return std::string(std::strerror(e)) + " (" + std::to_string(e) + ")";
}
#endif

std::string probe_alloc(long long mib) {
  std::vector<void *> blocks;
  long long got = 0;
  std::string out;
  for (; got < mib; ++got) {
#if defined(_WIN32)
    void *b = VirtualAlloc(nullptr, std::size_t{1} << 20, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#else
    void *b = std::malloc(std::size_t{1} << 20);
#endif
    if (!b)
      break;
    std::memset(b, 0x5a, std::size_t{1} << 20);
    blocks.push_back(b);
  }
  out = got < mib ? denied("an allocation failed after " + std::to_string(got) + " MiB")
                  : allowed(std::to_string(got) + " MiB");
  for (void *b : blocks) {
#if defined(_WIN32)
    VirtualFree(b, 0, MEM_RELEASE);
#else
    std::free(b);
#endif
  }
  return out;
}

} // namespace

void warm_up_probes() {
#if defined(_WIN32)
  WSADATA wsa{};
  if (WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != INVALID_SOCKET)
      closesocket(s);
  }
#endif
}

std::string probe(const Probe &p) {
#if defined(_WIN32)
  if (p.what == "file") {
    const HANDLE f = CreateFileW(std::filesystem::path(p.path).wstring().c_str(), GENERIC_READ,
                                 FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE)
      return denied(error_text(GetLastError()));
    CloseHandle(f);
    return allowed("it opened " + p.path);
  }
  if (p.what == "write") {
    const std::filesystem::path at = std::filesystem::path(p.path) / "sh17-probe.txt";
    const HANDLE f = CreateFileW(at.wstring().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE)
      return denied(error_text(GetLastError()));
    CloseHandle(f);
    DeleteFileW(at.wstring().c_str());
    return allowed("it made " + at.string());
  }
  if (p.what == "socket") {
    const SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET)
      return denied("socket: WSA error " + std::to_string(WSAGetLastError()));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<u_short>(p.port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int r = connect(s, reinterpret_cast<const sockaddr *>(&a), sizeof(a));
    const int e = WSAGetLastError();
    closesocket(s);
    return r == 0 ? allowed("it connected to port " + std::to_string(p.port))
                  : denied("connect: WSA error " + std::to_string(e));
  }
  if (p.what == "process") {
    wchar_t dir[MAX_PATH] = L"C:\\Windows";
    GetEnvironmentVariableW(L"SystemRoot", dir, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(dir) + L"\\System32\\cmd.exe\" /c exit 0";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr,
                        nullptr, &si, &pi))
      return denied(error_text(GetLastError()));
    TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return allowed("it started cmd.exe");
  }
  if (p.what == "open_process") {
    const HANDLE h = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION, FALSE,
                                 static_cast<DWORD>(p.pid));
    if (!h)
      return denied(error_text(GetLastError()));
    CloseHandle(h);
    return allowed("it opened process " + std::to_string(p.pid));
  }
  if (p.what == "clipboard") {
    // Without win32k lockdown it could load user32; the job's UI restrictions then refuse the
    // clipboard.
    const HMODULE user32 = LoadLibraryW(L"user32.dll");
    if (!user32)
      return denied("user32 could not load: " + error_text(GetLastError()));
    using Open = BOOL(WINAPI *)(HWND);
    using Close = BOOL(WINAPI *)();
    const auto open = reinterpret_cast<Open>(GetProcAddress(user32, "OpenClipboard"));
    const auto close = reinterpret_cast<Close>(GetProcAddress(user32, "CloseClipboard"));
    if (!open || !close)
      return denied("user32 has no clipboard");
    if (!open(nullptr))
      return denied("OpenClipboard: " + error_text(GetLastError()));
    close();
    return allowed("it opened the clipboard");
  }
  if (p.what == "exec_memory") {
    if (void *x = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE)) {
      VirtualFree(x, 0, MEM_RELEASE);
      return allowed("it mapped read-write-execute memory");
    }
    const DWORD e = GetLastError();
    void *rw = VirtualAlloc(nullptr, 4096, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    DWORD old = 0;
    const bool flipped = rw && VirtualProtect(rw, 4096, PAGE_EXECUTE_READ, &old);
    const DWORD e2 = GetLastError();
    if (rw)
      VirtualFree(rw, 0, MEM_RELEASE);
    if (flipped)
      return allowed("it made read-write memory executable");
    return denied("VirtualAlloc: " + error_text(e) + ", VirtualProtect: " + error_text(e2));
  }
#else
  if (p.what == "file") {
    const int fd = ::open(p.path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0)
      return denied(errno_text(errno));
    ::close(fd);
    return allowed("it opened " + p.path);
  }
  if (p.what == "write") {
    const std::string at = (std::filesystem::path(p.path) / "sh17-probe.txt").string();
    const int fd = ::open(at.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0)
      return denied(errno_text(errno));
    ::close(fd);
    ::unlink(at.c_str());
    return allowed("it made " + at);
  }
  if (p.what == "socket") {
    const int s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0)
      return denied("socket: " + errno_text(errno));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(static_cast<std::uint16_t>(p.port));
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int r = ::connect(s, reinterpret_cast<const sockaddr *>(&a), sizeof(a));
    const int e = errno;
    ::close(s);
    return r == 0 ? allowed("it connected to port " + std::to_string(p.port))
                  : denied("connect: " + errno_text(e));
  }
  if (p.what == "process") {
    const pid_t pid = ::fork();
    if (pid < 0)
      return denied(errno_text(errno));
    if (pid == 0)
      ::_exit(0);
    int st = 0;
    ::waitpid(pid, &st, 0);
    return allowed("it forked");
  }
  if (p.what == "open_process") {
    if (::kill(static_cast<pid_t>(p.pid), 0) != 0)
      return denied("kill: " + errno_text(errno));
    return allowed("it may signal process " + std::to_string(p.pid));
  }
  if (p.what == "clipboard")
    return denied("no clipboard is reached from here on this platform");
  if (p.what == "exec_memory") {
    void *x = ::mmap(nullptr, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS,
                     -1, 0);
    if (x != MAP_FAILED) {
      ::munmap(x, 4096);
      return allowed("it mapped read-write-execute memory");
    }
    return denied("mmap: " + errno_text(errno));
  }
#endif
  if (p.what == "alloc")
    return probe_alloc(p.mib);
  return denied("no such probe: " + p.what);
}
#endif

} // namespace ari_sandbox

/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// proc_echo: the program ariadne_proc_test and the proc-run document tests run instead of cat or
// sh, so they run the same on every platform (docs/roadmap/ARIADNE_STDIO.md 5.10). It does what its
// arguments say, in order, then exits 0:
//
//   echo            copy stdin to stdout until EOF
//   count           read stdin to EOF and print how many bytes came
//   out N / err N   write N bytes ('x') to stdout / stderr
//   print TEXT      write TEXT and a newline to stdout
//   argv            write every argument after this one to stdout, each ended by a NUL, and stop
//   env NAME        write NAME's value and a newline, or "<unset>"
//   envall          write each environment variable's name, one a line, sorted
//   cwd             write the working folder and a newline
//   fds             POSIX: write how many descriptors above 2 are open, and a newline
//   sleep MS        sleep MS milliseconds
//   ignore-term     POSIX: ignore SIGTERM from here on
//   spawn-sleeper MS  start a copy of itself that sleeps MS ms and then writes "late" (it keeps
//                   this one's stdout), and don't wait for it
//   close-stdin     close stdin
//   crash           abort
//   exit CODE       exit with CODE now

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <fcntl.h>
#include <io.h>
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#else
#include <csignal>
#include <fcntl.h>
#include <unistd.h>
extern char **environ;
#endif

namespace {

void write_all(std::FILE *f, const char *data, std::size_t n) {
  std::fwrite(data, 1, n, f);
  std::fflush(f);
}

void write_n(std::FILE *f, long long n) {
  std::string chunk(65536, 'x');
  while (n > 0) {
    const std::size_t k = static_cast<std::size_t>(std::min<long long>(n, 65536));
    std::fwrite(chunk.data(), 1, k, f);
    n -= static_cast<long long>(k);
  }
  std::fflush(f);
}

long long number(const char *s) { return std::strtoll(s, nullptr, 10); }

} // namespace

int main(int argc, char **argv) {
#if defined(_WIN32)
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); // no dialog, no error report
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
  // main's argv is in the ANSI code page: every argument as Windows split the command line, in
  // UTF-8, so `print` and `argv` write what the caller passed.
  std::vector<std::string> utf8;
  std::vector<char *> utf8_argv;
  int wargc = 0;
  if (LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc)) {
    for (int k = 0; k < wargc; ++k) {
      const int wn = static_cast<int>(wcslen(wargv[k]));
      const int n = WideCharToMultiByte(CP_UTF8, 0, wargv[k], wn, nullptr, 0, nullptr, nullptr);
      std::string u(static_cast<std::size_t>(n), '\0');
      WideCharToMultiByte(CP_UTF8, 0, wargv[k], wn, u.data(), n, nullptr, nullptr);
      utf8.push_back(std::move(u));
    }
    LocalFree(wargv);
    for (std::string &u : utf8)
      utf8_argv.push_back(u.data());
    utf8_argv.push_back(nullptr);
    argc = static_cast<int>(utf8.size());
    argv = utf8_argv.data();
  }
#endif
  for (int i = 1; i < argc; ++i) {
    const std::string op = argv[i];
    const auto arg = [&]() -> const char * {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "proc_echo: %s needs a value\n", op.c_str());
        std::exit(2);
      }
      return argv[++i];
    };
    if (op == "echo") {
      char buf[65536];
      std::size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, stdin)) > 0)
        write_all(stdout, buf, n);
    } else if (op == "count") {
      char buf[65536];
      long long total = 0;
      std::size_t n;
      while ((n = std::fread(buf, 1, sizeof buf, stdin)) > 0)
        total += static_cast<long long>(n);
      std::printf("%lld\n", total);
      std::fflush(stdout);
    } else if (op == "out") {
      write_n(stdout, number(arg()));
    } else if (op == "err") {
      write_n(stderr, number(arg()));
    } else if (op == "print") {
      const char *t = arg();
      std::printf("%s\n", t);
      std::fflush(stdout);
    } else if (op == "argv") {
      for (int k = i + 1; k < argc; ++k)
        write_all(stdout, argv[k], std::strlen(argv[k]) + 1);
      return 0;
    } else if (op == "env") {
      const char *name = arg();
      const char *v = std::getenv(name);
      std::printf("%s\n", v ? v : "<unset>");
      std::fflush(stdout);
    } else if (op == "envall") {
      std::vector<std::string> names;
#if defined(_WIN32)
      wchar_t *block = GetEnvironmentStringsW();
      for (const wchar_t *p = block; p && *p; p += wcslen(p) + 1) {
        std::wstring w(p);
        const std::size_t eq = w.find(L'=', 1); // "=C:=C:\..." entries start with '='
        std::string name;
        for (wchar_t c : w.substr(0, eq))
          name.push_back(c < 128 ? static_cast<char>(c) : '?');
        names.push_back(name);
      }
      if (block)
        FreeEnvironmentStringsW(block);
#else
      for (char **e = environ; e && *e; ++e) {
        const char *eq = std::strchr(*e, '=');
        names.emplace_back(*e, eq ? static_cast<std::size_t>(eq - *e) : std::strlen(*e));
      }
#endif
      std::sort(names.begin(), names.end());
      for (const std::string &n : names)
        std::printf("%s\n", n.c_str());
      std::fflush(stdout);
    } else if (op == "cwd") {
#if defined(_WIN32)
      char buf[32768];
      const DWORD n = GetCurrentDirectoryA(sizeof buf, buf);
      std::printf("%.*s\n", static_cast<int>(n), buf);
#else
      char buf[4096];
      std::printf("%s\n", getcwd(buf, sizeof buf) ? buf : "?");
#endif
      std::fflush(stdout);
    } else if (op == "fds") {
#if defined(_WIN32)
      std::printf("0\n");
#else
      int open_fds = 0;
      for (int fd = 3; fd < 1024; ++fd)
        if (fcntl(fd, F_GETFD) != -1)
          ++open_fds;
      std::printf("%d\n", open_fds);
#endif
      std::fflush(stdout);
    } else if (op == "sleep") {
      std::this_thread::sleep_for(std::chrono::milliseconds(number(arg())));
    } else if (op == "ignore-term") {
#if !defined(_WIN32)
      std::signal(SIGTERM, SIG_IGN);
#endif
    } else if (op == "spawn-sleeper") {
      const std::string ms = arg();
#if defined(_WIN32)
      char self[32768];
      GetModuleFileNameA(nullptr, self, sizeof self);
      std::string cmd = std::string("\"") + self + "\" sleep " + ms + " print late";
      STARTUPINFOA si{};
      si.cb = sizeof si;
      si.dwFlags = STARTF_USESTDHANDLES;
      si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
      si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
      si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
      PROCESS_INFORMATION pi{};
      if (CreateProcessA(self, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
      }
#else
      if (fork() == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(number(ms.c_str())));
        std::printf("late\n");
        std::fflush(stdout);
        _exit(0);
      }
#endif
    } else if (op == "close-stdin") {
      std::fclose(stdin);
#if !defined(_WIN32)
      ::close(0);
#endif
    } else if (op == "crash") {
      std::abort();
    } else if (op == "exit") {
      const int code = static_cast<int>(number(arg()));
      std::fflush(stdout);
      std::fflush(stderr);
      std::exit(code);
    } else {
      std::fprintf(stderr, "proc_echo: unknown op %s\n", op.c_str());
      return 2;
    }
  }
  return 0;
}

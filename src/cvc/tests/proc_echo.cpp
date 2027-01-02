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
//   lines           copy stdin to stdout a line at a time, each written as soon as it is read
//   count           read stdin to EOF and print how many bytes came
//   out N / err N   write N bytes ('x') to stdout / stderr
//   print TEXT      write TEXT (UTF-8, on Windows too) and a newline to stdout
//   trickle N MS    write the lines "1" to "N" to stdout, sleeping MS milliseconds after each
//   utf8-split      write a euro sign to stdout in two writes, 200 ms apart, then a newline
//   argv            write every argument after this one to stdout, each ended by a NUL, and stop
//   argv-narrow     as argv, but as a C main() gets them: on Windows in the ANSI code page, which
//                   Windows makes from the command line by best-fit conversion
//   env NAME        write NAME's value (UTF-8, on Windows too) and a newline, or "<unset>"
//   envall          write each environment variable's name, one a line, sorted
//   cwd             write the working folder (UTF-8, on Windows too) and a newline
//   arg0            write its own argv[0] as it was given (UTF-8, on Windows too), and a newline
//   fds             POSIX: write how many descriptors above 2 are open (up to the descriptor
//                   limit), and a newline
//   sleep MS        sleep MS milliseconds
//   ignore-term     POSIX: ignore SIGTERM from here on
//   on-term MS      POSIX: from here on SIGTERM makes it clean up: MS ms later it writes "saved"
//                   and a newline to stdout, and exits 0
//   count-term MS   POSIX: wait for a SIGTERM, without sleeping, then MS ms more, and write how
//                   many came and a newline to stdout. It asks for the time all the while: under
//                   ThreadSanitizer a handler runs at the program's next call, never in a loop
//                   without one
//   hand-over       POSIX: start a copy of itself that does the arguments after this one; this one
//                   only waits, and SIGTERM ends it at once, as a shell that runs a program
//   leave           POSIX: start a copy of itself that leaves the group (setsid) and does the
//                   arguments after this one; once it has left, this one exits 0
//   spawn-sleeper MS  start a copy of itself that sleeps MS ms and then writes "late" (it keeps
//                   this one's stdout), write "sleeper PID" and a newline to stderr, and don't wait
//                   for it
//   close-stdin     close stdin
//   close-stdout    close stdout
//   write-until-fails  write to stdout until a write fails, then write "write failed" and a
//                   newline to stderr (on POSIX, SIGPIPE is ignored first)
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

#if !defined(_WIN32)
volatile std::sig_atomic_t terms = 0, cleanup_ms = 0;
extern "C" void count_term(int) { terms = terms + 1; }
extern "C" void clean_up(int) { // only what a signal handler may call
  usleep(static_cast<useconds_t>(cleanup_ms) * 1000);
  (void)!::write(1, "saved\n", 6);
  _exit(0);
}
#endif

#if defined(_WIN32)
// UTF-16 text as UTF-8.
std::string utf8_of(const wchar_t *w) {
  const int wn = static_cast<int>(wcslen(w));
  const int n = WideCharToMultiByte(CP_UTF8, 0, w, wn, nullptr, 0, nullptr, nullptr);
  std::string u(static_cast<std::size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, wn, u.data(), n, nullptr, nullptr);
  return u;
}
#endif

} // namespace

int main(int argc, char **argv) {
  char **const narrow_argv = argv;
  const int narrow_argc = argc;
#if defined(_WIN32)
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT); // no dialog, no error report
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
  _setmode(_fileno(stderr), _O_BINARY);
  // main's argv is in the ANSI code page: every argument as Windows split the command line, in
  // UTF-8, so `print` and `argv` write what the caller passed. argv-narrow keeps main's.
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
    } else if (op == "lines") {
      std::string line;
      for (int c = std::fgetc(stdin); c != EOF; c = std::fgetc(stdin)) {
        line.push_back(static_cast<char>(c));
        if (c == '\n') {
          write_all(stdout, line.data(), line.size());
          line.clear();
        }
      }
      write_all(stdout, line.data(), line.size());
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
    } else if (op == "trickle") {
      const long long n = number(arg());
      const long long ms = number(arg());
      for (long long k = 1; k <= n; ++k) {
        std::printf("%lld\n", k);
        std::fflush(stdout);
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
      }
    } else if (op == "utf8-split") {
      write_all(stdout, "\xe2\x82", 2);
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      write_all(stdout, "\xac\n", 2);
    } else if (op == "argv") {
      for (int k = i + 1; k < argc; ++k)
        write_all(stdout, argv[k], std::strlen(argv[k]) + 1);
      return 0;
    } else if (op == "argv-narrow") { // the same split, so the same index
      for (int k = i + 1; k < narrow_argc; ++k)
        write_all(stdout, narrow_argv[k], std::strlen(narrow_argv[k]) + 1);
      return 0;
    } else if (op == "env") {
      const char *name = arg();
#if defined(_WIN32)
      // The CRT's narrow environment is the ANSI code page's: read it wide, write UTF-8.
      std::wstring wname;
      for (const char *c = name; *c; ++c)
        wname.push_back(static_cast<wchar_t>(static_cast<unsigned char>(*c))); // names are ASCII
      const wchar_t *wv = _wgetenv(wname.c_str());
      std::printf("%s\n", wv ? utf8_of(wv).c_str() : "<unset>");
#else
      const char *v = std::getenv(name);
      std::printf("%s\n", v ? v : "<unset>");
#endif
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
      static wchar_t buf[32768]; // read wide, written UTF-8
      const DWORD n = GetCurrentDirectoryW(32768, buf);
      const std::string u = utf8_of(n < 32768 ? buf : L"?");
      std::printf("%s\n", u.c_str());
#else
      char buf[4096];
      std::printf("%s\n", getcwd(buf, sizeof buf) ? buf : "?");
#endif
      std::fflush(stdout);
    } else if (op == "arg0") {
#if defined(_WIN32)
      int wargc = 0;
      LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
      std::printf("%s\n", wargv && wargc > 0 ? utf8_of(wargv[0]).c_str() : "?");
      if (wargv)
        LocalFree(wargv);
#else
      std::printf("%s\n", argv[0]);
#endif
      std::fflush(stdout);
    } else if (op == "fds") {
#if defined(_WIN32)
      std::printf("0\n");
#else
      // Every descriptor up to the limit (an inherited one can sit high: past 65536 where the limit
      // allows it).
      long limit = sysconf(_SC_OPEN_MAX);
      if (limit < 0 || limit > (1L << 24))
        limit = 1L << 24;
      int open_fds = 0;
      for (long fd = 3; fd < limit; ++fd)
        if (fcntl(static_cast<int>(fd), F_GETFD) != -1)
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
    } else if (op == "on-term") {
      const long long ms = number(arg());
#if defined(_WIN32)
      (void)ms;
#else
      cleanup_ms = static_cast<std::sig_atomic_t>(ms);
      std::signal(SIGTERM, clean_up);
#endif
    } else if (op == "count-term") {
      const long long ms = number(arg());
#if defined(_WIN32)
      (void)ms;
#else
      std::signal(SIGTERM, count_term);
      std::printf("counting\n");
      std::fflush(stdout);
      while (terms == 0)
        (void)std::chrono::steady_clock::now();
      const auto first = std::chrono::steady_clock::now();
      while (std::chrono::steady_clock::now() - first < std::chrono::milliseconds(ms)) {
      }
      std::printf("%d\n", static_cast<int>(terms));
      std::fflush(stdout);
#endif
    } else if (op == "hand-over") {
#if !defined(_WIN32)
      if (fork() != 0)
        for (;;)
          pause();
#endif
    } else if (op == "leave") {
#if !defined(_WIN32)
      int left[2];
      if (pipe(left) != 0)
        return 3;
      if (fork() != 0) {
        char c;
        ::close(left[1]);
        (void)!::read(left[0], &c, 1); // its end: the copy has closed it
        _exit(0);
      }
      setsid();
      ::close(left[0]);
      ::close(left[1]);
#endif
    } else if (op == "spawn-sleeper") {
      const std::string ms = arg();
#if defined(_WIN32)
      wchar_t self[32768];
      GetModuleFileNameW(nullptr, self, 32768);
      std::wstring cmd = std::wstring(L"\"") + self + L"\" sleep ";
      for (char c : ms)
        cmd.push_back(static_cast<wchar_t>(c));
      cmd += L" print late";
      STARTUPINFOW si{};
      si.cb = sizeof si;
      si.dwFlags = STARTF_USESTDHANDLES;
      si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
      si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
      si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
      PROCESS_INFORMATION pi{};
      if (CreateProcessW(self, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi)) {
        std::fprintf(stderr, "sleeper %lu\n", static_cast<unsigned long>(pi.dwProcessId));
        std::fflush(stderr);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
      }
#else
      const pid_t sleeper = fork();
      if (sleeper == 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(number(ms.c_str())));
        std::printf("late\n");
        std::fflush(stdout);
        _exit(0);
      }
      if (sleeper > 0) {
        std::fprintf(stderr, "sleeper %ld\n", static_cast<long>(sleeper));
        std::fflush(stderr);
      }
#endif
    } else if (op == "close-stdin") {
      std::fclose(stdin);
#if !defined(_WIN32)
      ::close(0);
#endif
    } else if (op == "close-stdout") {
      std::fclose(stdout);
#if !defined(_WIN32)
      ::close(1);
#endif
    } else if (op == "write-until-fails") {
#if !defined(_WIN32)
      std::signal(SIGPIPE, SIG_IGN);
#endif
      const std::string chunk(65536, 'x');
      while (std::fwrite(chunk.data(), 1, chunk.size(), stdout) == chunk.size() &&
             std::fflush(stdout) == 0) {
      }
      write_all(stderr, "write failed\n", 13);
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

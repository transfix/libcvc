/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// fuzz_win_cmdline: the command line proc-run builds for a Windows program (cvc/core/process.h,
// docs/roadmap/ARIADNE_STDIO.md 5.10). The input is a list of arguments, split at each 0x01 byte
// (a NUL, which no argument may hold, is dropped). What it holds, beyond not crashing:
//   - windows_command_line's line, split by split_windows_command_line (CommandLineToArgvW's rules,
//     written out), gives back the program and exactly those arguments;
//   - on Windows, CommandLineToArgvW itself agrees, for arguments that are UTF-8;
//   - the input as a raw command line splits without crashing, into at least argv[0], and on
//     Windows as CommandLineToArgvW splits it.

#include "fuzz_harness.h"

#include <cstdlib>
#include <cvc/core/process.h>
#include <string>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// After windows.h, which it needs.
#include <shellapi.h>
#endif

namespace {

void require(bool ok) {
  if (!ok)
    std::abort();
}

#if defined(_WIN32)
bool to_wide(const std::string &s, std::wstring &out) {
  out.clear();
  if (s.empty())
    return true;
  const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(),
                                    static_cast<int>(s.size()), nullptr, 0);
  if (n <= 0)
    return false;
  out.assign(static_cast<std::size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
  return true;
}
#endif

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t *data, std::size_t size) {
  const std::string raw(reinterpret_cast<const char *>(data), size);
  std::vector<std::string> args(1);
  for (char c : raw) {
    if (c == '\x01')
      args.emplace_back();
    else if (c != '\0')
      args.back().push_back(c);
  }
  if (args.size() > 300)
    args.resize(300);
  const std::string program = "C:\\Program Files\\Tool\\tool.exe";
  const std::string line = cvc::process::windows_command_line(program, args);
  const std::vector<std::string> back = cvc::process::split_windows_command_line(line);
  require(back.size() == args.size() + 1);
  require(back[0] == program);
  for (std::size_t i = 0; i < args.size(); ++i)
    require(back[i + 1] == args[i]);

#if defined(_WIN32)
  bool utf8 = true;
  std::vector<std::wstring> wide(args.size());
  for (std::size_t i = 0; i < args.size() && utf8; ++i)
    utf8 = to_wide(args[i], wide[i]);
  std::wstring wline;
  if (utf8 && to_wide(line, wline)) {
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(wline.c_str(), &argc);
    require(argv != nullptr);
    require(static_cast<std::size_t>(argc) == args.size() + 1);
    for (std::size_t i = 0; i < args.size(); ++i)
      require(wide[i] == argv[i + 1]);
    LocalFree(argv);
  }
#endif

  // Any text as a command line: split without crashing, and on Windows as Windows splits it (a
  // line that is not empty, starts with no blank and holds no NUL: CommandLineToArgvW reads an
  // empty one as this program's own name).
  const std::vector<std::string> split = cvc::process::split_windows_command_line(raw);
  require(!split.empty());
#if defined(_WIN32)
  std::wstring wraw;
  if (!raw.empty() && raw[0] != ' ' && raw[0] != '\t' && raw.find('\0') == std::string::npos &&
      to_wide(raw, wraw)) {
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(wraw.c_str(), &argc);
    require(argv != nullptr);
    require(static_cast<std::size_t>(argc) == split.size());
    for (std::size_t i = 0; i < split.size(); ++i) {
      std::wstring w;
      require(to_wide(split[i], w));
      require(w == argv[i]);
    }
    LocalFree(argv);
  }
#endif
  return 0;
}

std::vector<std::string> cvc_fuzz_seeds() {
  return {
      std::string("plain\x01two words\x01\x01tab\there"),
      std::string("\"quoted\"\x01"
                  "a\"b\x01trailing\\\x01\\\\\"x"),
      std::string("ends \x01 \x01\"\x01\"\"\x01\\"),
      std::string("caf\xc3\xa9\x01%PATH%\x01"
                  "a&b|c<d>e^f"),
      std::string("--opt=\"x y\"\x01\\\\server\\share\\\x01"
                  "C:\\dir with space\\"),
  };
}

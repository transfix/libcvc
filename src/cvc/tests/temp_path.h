/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// A test's own folder or file under the temp directory, under a name no other process uses.
//
// The same test binary often runs in several processes at once: CTest's threads_auto entries run
// the Ariadne suites whole beside each case's own entry, and on a shared machine several checkouts
// run them too. Under a fixed name (temp/"ariadne_mounts_net") one process removed or rewrote the
// files another was reading, and on Windows the test failed with "remove_all: The process cannot
// access the file because it is being used by another process". A test's own name carries the
// process's id and a steady_clock count, the way the runtime suite's TempDocs tags its documents;
// a helper's folder, shared by the cases that write through it, carries the process's id.

#pragma once

#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace cvc_test {

// This process's id, as text: the tag that makes a name this process's. A file a test must put in
// the working directory, which every copy of the binary shares too, is named with it.
inline std::string process_id() {
#ifdef _WIN32
  return std::to_string(static_cast<long long>(::_getpid()));
#else
  return std::to_string(static_cast<long long>(::getpid()));
#endif
}

// `name` under the temp directory with `tag` before its extension, if it has one, so what goes by
// the extension still finds it: ("doc.ari", "_7") is temp/"doc_7.ari".
inline std::filesystem::path tagged_temp_path(const std::string &name, const std::string &tag) {
  const std::string::size_type dot = name.rfind('.');
  if (dot == std::string::npos || dot == 0)
    return std::filesystem::temp_directory_path() / (name + tag);
  return std::filesystem::temp_directory_path() / (name.substr(0, dot) + tag + name.substr(dot));
}

// `name` under the temp directory, tagged with this process's id and a steady_clock count
// ("doc.ari" becomes "doc_<pid>_<count>.ari"): a test's own.
inline std::filesystem::path own_temp_path(const std::string &name) {
  const long long count =
      static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count());
  return tagged_temp_path(name, "_" + process_id() + "_" + std::to_string(count));
}

// `name` under the temp directory, tagged with this process's id alone, so it is the same on every
// call: the folder of a helper that many cases write through. They share it one after another, as
// they shared the fixed folder, and no other process does. Left in place, as the fixed folder was.
inline std::filesystem::path process_temp_path(const std::string &name) {
  return tagged_temp_path(name, "_" + process_id());
}

// The folder own_temp_path(name), removed with whatever is in it when this goes out of scope. It is
// the path itself, so it goes where the fixed folder's path went; nothing is made here, so the test
// makes the folder as it did before. (A file's path goes to std::ofstream, which takes a
// std::filesystem::path and nothing derived from it: a file is TempFiles::add's.) Declare it before
// what holds files open in it (the app, a runtime), so that it goes after them.
struct TempPath : std::filesystem::path {
  explicit TempPath(const std::string &name) : std::filesystem::path(own_temp_path(name)) {}
  TempPath(const TempPath &) = delete;
  TempPath &operator=(const TempPath &) = delete;
  ~TempPath() {
    std::error_code ec;
    std::filesystem::remove_all(*this, ec);
  }
};

// The files a test writes straight under the temp directory, each at own_temp_path(name), all
// removed when this goes out of scope.
struct TempFiles {
  std::vector<std::filesystem::path> paths;
  TempFiles() = default;
  TempFiles(const TempFiles &) = delete;
  TempFiles &operator=(const TempFiles &) = delete;
  ~TempFiles() {
    for (const std::filesystem::path &p : paths) {
      std::error_code ec;
      std::filesystem::remove_all(p, ec);
    }
  }
  // own_temp_path(name), for the test to write; removed with the rest.
  std::filesystem::path add(const std::string &name) {
    paths.push_back(own_temp_path(name));
    return paths.back();
  }
  // `text` written to add(name); the file's path.
  std::string write(const std::string &name, const std::string &text) {
    const std::filesystem::path p = add(name);
    std::ofstream(p) << text;
    return p.string();
  }
};

} // namespace cvc_test

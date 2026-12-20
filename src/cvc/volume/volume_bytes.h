/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

#ifndef CVC_VOLUME_VOLUME_BYTES_H
#define CVC_VOLUME_VOLUME_BYTES_H

// The bytes a volume reader reads (rawiv_io.cpp, mrc_io.cpp): a file, or bytes in memory. A sandbox
// process reads from memory, since it may open no file (docs/roadmap/ARIADNE_SHELL_SH17.md 4.6,
// SH17d), and the readers parse both the same way. Internal to libcvc.

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cvc/core/exception.h>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace cvc {

class volume_bytes {
public:
  // `filename`, opened for reading. Throws read_error when it can't be opened or measured.
  explicit volume_bytes(const std::string &filename) : _name(filename) {
    _file = std::fopen(filename.c_str(), "rb");
    if (!_file)
      throw read_error("Error opening file '" + filename + "': " + why(errno));
    std::error_code ec;
    _size = static_cast<std::uint64_t>(std::filesystem::file_size(filename, ec));
    if (ec) {
      std::fclose(_file);
      throw read_error("Error stat-ing file '" + filename + "': " + ec.message());
    }
  }
  // `size` bytes at `data`, which outlive this; `name` names them in errors.
  volume_bytes(const unsigned char *data, std::size_t size, std::string name)
      : _data(data), _size(size), _name(std::move(name)) {}
  ~volume_bytes() {
    if (_file)
      std::fclose(_file);
  }
  volume_bytes(const volume_bytes &) = delete;
  volume_bytes &operator=(const volume_bytes &) = delete;

  const std::string &name() const { return _name; }
  std::uint64_t size() const { return _size; }

  // `n` bytes at `offset` into `out`. Throws read_error when they are not all there, before
  // writing any: "Error reading file 'x'", or with `data`, "Error reading volume data in file 'x'".
  void read(std::uint64_t offset, void *out, std::size_t n, bool data = false) const {
    const std::string what =
        std::string(data ? "Error reading volume data in file '" : "Error reading file '") + _name +
        "': ";
    if (offset > _size || n > _size - offset)
      throw read_error(what + "it ends at " + std::to_string(_size) + " bytes");
    if (!_file) {
      std::memcpy(out, _data + offset, n);
      return;
    }
#if defined(_WIN32)
    const int sought = _fseeki64(_file, static_cast<long long>(offset), SEEK_SET);
#else
    const int sought = fseeko(_file, static_cast<off_t>(offset), SEEK_SET);
#endif
    if (sought != 0)
      throw read_error(what + why(errno));
    if (std::fread(out, 1, n, _file) != n)
      throw read_error(what + (std::ferror(_file) ? why(errno) : std::string("unexpected end")));
  }

private:
  static std::string why(int err) {
    return std::error_code(err, std::generic_category()).message();
  }

  std::FILE *_file = nullptr;
  const unsigned char *_data = nullptr;
  std::uint64_t _size = 0;
  std::string _name;
};

} // namespace cvc

#endif // CVC_VOLUME_VOLUME_BYTES_H

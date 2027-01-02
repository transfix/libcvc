/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Real places, the fetch (cvc/world/real_place.h): the services' replies through the app's HTTP
// client, kept in a content cache. Nothing here is deterministic; real_place.cpp builds the world
// from what this returns.

#include <algorithm>
#include <boost/property_tree/json_parser.hpp>
#include <boost/property_tree/ptree.hpp>
#include <chrono>
#include <ctime>
#include <cvc/net/http_client.h>
#include <cvc/state/state_blob_store.h> // sha256_hex
#include <cvc/world/osm.h>
#include <cvc/world/real_place.h>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace cvc {
namespace world {

namespace {

namespace fs = std::filesystem;
namespace pt = boost::property_tree;

std::string sha256_of(const std::string &s) {
  return sha256_hex(reinterpret_cast<const unsigned char *>(s.data()), s.size());
}

std::string utc_now() {
  const std::time_t t = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
  std::tm tm{};
#ifdef _WIN32
  gmtime_s(&tm, &t);
#else
  gmtime_r(&t, &tm);
#endif
  char b[32];
  std::strftime(b, sizeof b, "%Y-%m-%dT%H:%M:%SZ", &tm);
  return b;
}

bool read_file(const fs::path &path, std::string &out) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return false;
  std::ostringstream s;
  s << in.rdbuf();
  out = s.str();
  return static_cast<bool>(in) || in.eof();
}

// Write via a temporary name and a rename, so a reader never sees half a file. The name is this
// write's own (the clock and the thread): two threads or processes may fetch one place at once.
void write_file(const fs::path &path, const std::string &bytes) {
  const auto ticks = std::chrono::steady_clock::now().time_since_epoch().count();
  const auto thread = std::hash<std::thread::id>{}(std::this_thread::get_id());
  const fs::path tmp =
      path.string() + "." + std::to_string(ticks) + "_" + std::to_string(thread) + ".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
      throw std::runtime_error("real_place: cannot write " + tmp.string());
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!out)
      throw std::runtime_error("real_place: cannot write " + tmp.string());
  }
  std::error_code ec;
  fs::rename(tmp, path, ec);
  if (ec) {
    fs::remove(path, ec);
    fs::rename(tmp, path, ec);
    if (ec) {
      const std::string why = ec.message();
      fs::remove(tmp, ec);
      throw std::runtime_error("real_place: cannot write " + path.string() + ": " + why);
    }
  }
}

// The cached reply for `uri`, if the cache has one whose bytes match its record.
bool cached(const std::string &dir, const std::string &uri, real_place_input &out) {
  if (dir.empty())
    return false;
  const std::string key = sha256_of(uri);
  std::string record, bytes;
  if (!read_file(fs::path(dir) / (key + ".json"), record) ||
      !read_file(fs::path(dir) / (key + ".bin"), bytes))
    return false;
  try {
    std::istringstream in(record);
    pt::ptree j;
    pt::read_json(in, j);
    if (j.get<std::string>("uri", "") != uri ||
        j.get<std::string>("sha256", "") != sha256_of(bytes))
      return false;
    out.uri = uri;
    out.sha256 = j.get<std::string>("sha256");
    out.retrieved = j.get<std::string>("retrieved", "");
    out.bytes = std::make_shared<const std::string>(std::move(bytes));
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

void keep(const std::string &dir, const real_place_input &in) {
  if (dir.empty())
    return;
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec)
    throw std::runtime_error("real_place: cannot make the cache " + dir + ": " + ec.message());
  const std::string key = sha256_of(in.uri);
  write_file(fs::path(dir) / (key + ".bin"), *in.bytes);
  pt::ptree j;
  j.put("uri", in.uri);
  j.put("sha256", in.sha256);
  j.put("retrieved", in.retrieved);
  j.put("bytes", in.bytes->size());
  std::ostringstream o;
  pt::write_json(o, j);
  write_file(fs::path(dir) / (key + ".json"), o.str());
}

// GET `uri`, trying again after a transport failure, a 5xx or a 429. `take` is given the reply and
// returns the bytes to keep; it throws std::runtime_error for one that is not what was asked for
// (an error the service answers with 200).
real_place_input get(const std::string &uri, std::size_t max_bytes,
                     const real_place_fetch_options &options,
                     const std::function<std::string(const std::string &)> &take) {
  real_place_input in;
  if (cached(options.cache_dir, uri, in))
    return in;
  cvc::net::HttpRequest req;
  req.url = uri;
  req.max_bytes = max_bytes;
  req.timeout_secs = 180;
  req.user_agent = "libcvc-real-place/" + std::to_string(real_place_generator_version);
  const int attempts = options.attempts < 1 ? 1 : options.attempts;
  std::string last;
  bool slow_down = false;
  for (int a = 0; a < attempts; ++a) {
    if (a > 0) {
      const int ms = (slow_down ? 5000 : 1000) << std::min(a - 1, 6);
      if (options.sleep)
        options.sleep(ms);
      else
        std::this_thread::sleep_for(std::chrono::milliseconds(ms));
    }
    const cvc::net::HttpResponse r = options.send(req);
    slow_down = r.ok && r.status == 429;
    if (!r.ok) {
      last = r.error;
      continue;
    }
    if (r.status >= 500 || r.status == 429) {
      last = "HTTP " + std::to_string(r.status);
      continue;
    }
    if (r.status != 200)
      throw std::runtime_error("real_place: " + uri + " answered HTTP " + std::to_string(r.status));
    std::string bytes = take(r.body);
    in.uri = uri;
    in.sha256 = sha256_of(bytes);
    in.retrieved = utc_now();
    in.bytes = std::make_shared<const std::string>(std::move(bytes));
    keep(options.cache_dir, in);
    return in;
  }
  throw std::runtime_error("real_place: " + uri + " failed after " + std::to_string(attempts) +
                           " attempt(s): " + last);
}

} // namespace

real_place_inputs fetch_real_place(const real_place_params &p,
                                   const real_place_fetch_options &options) {
  if (!options.send)
    throw std::invalid_argument("real_place: fetch options have no send");
  const real_place_frame f = real_place_frame_of(p);
  const std::string osm_url = p.osm() ? real_place_osm_url(p, f) : std::string();
  real_place_inputs inputs;
  const std::size_t n = static_cast<std::size_t>(f.rows) * static_cast<std::size_t>(f.cols);
  inputs.dem =
      get(real_place_dem_url(f), n * 4 + (n + 7) / 8 + 4096, options, [&](const std::string &body) {
        decode_real_place_dem(body, f.rows, f.cols);
        return body;
      });
  if (p.osm())
    inputs.osm = get(osm_url, std::size_t(512) << 20, options,
                     [](const std::string &body) { return osm::to_json(osm::parse(body)); });
  return inputs;
}

real_place_inputs fetch_real_place(app &ctx, const real_place_params &p,
                                   const real_place_fetch_options &options) {
  real_place_fetch_options o = options;
  if (!o.send)
    o.send = [&ctx](const cvc::net::HttpRequest &req) {
      if (cvc::net::http_starts_async(ctx))
        throw std::runtime_error("real_place: fetching needs a blocking HTTP client (this one "
                                 "answers later, as the browser's fetch does): load the place's "
                                 "bundle by its bytes instead");
      return cvc::net::send(ctx, req);
    };
  return fetch_real_place(p, o);
}

} // namespace world
} // namespace cvc

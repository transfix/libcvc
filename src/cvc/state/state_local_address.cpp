/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.

  libcvc is distributed in the hope that it will be useful,
  but WITHOUT ANY WARRANTY; without even the implied warranty of
  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
  Lesser General Public License for more details.
*/

// local_address_toward, valid_reported_address, split_target, tcp_answers, unmapped_address and
// address_group (state_identity.h). A file of its own: Asio's Winsock headers must not meet
// state_identity.cpp's <windows.h>.

#include <cctype>
#include <cstring>
#include <cvc/state/state_identity.h>
#include <string>
#if !defined(__EMSCRIPTEN__) && !defined(__wasi__) // no sockets to ask, nor Boost.Asio
#include <boost/asio/connect.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/ip/address.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ip/udp.hpp>
#endif

namespace cvc {

bool split_target(std::string t, std::string &host, std::string &port) {
  for (const char *scheme : {"dns:///", "dns:", "ipv4:", "ipv6:"})
    if (t.rfind(scheme, 0) == 0) {
      t.erase(0, std::strlen(scheme));
      break;
    }
  if (const std::size_t s = t.find("://"); s != std::string::npos)
    t.erase(0, s + 3);
  if (const std::size_t slash = t.find('/'); slash != std::string::npos)
    t.erase(slash);
  host.clear();
  port.clear();
  if (!t.empty() && t.front() == '[') {
    const std::size_t close = t.find(']');
    if (close == std::string::npos)
      return false;
    host = t.substr(1, close - 1);
    // RFC 6874: in a URL, a zone id's "%" is written "%25" ("[fe80::1%25eth0]").
    if (const std::size_t zone = host.find("%25"); zone != std::string::npos)
      host.replace(zone, 3, "%");
    if (close + 1 < t.size()) {
      if (t[close + 1] != ':')
        return false; // only ":port" may follow the brackets
      port = t.substr(close + 2);
    }
  } else if (const std::size_t colon = t.rfind(':'); colon != std::string::npos) {
    host = t.substr(0, colon);
    port = t.substr(colon + 1);
  } else {
    host = t;
  }
  if (!port.empty()) { // a number, 0 to 65535
    if (port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos ||
        std::stoul(port) > 65535)
      return false;
  }
  return !host.empty();
}

std::string tcp_answers(const std::string &target, std::chrono::milliseconds timeout) {
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
  (void)target;
  (void)timeout;
  return std::string();
#else
  std::string host, port;
  if (!split_target(target, host, port))
    return "'" + target + "' names no host and port";
  if (port.empty())
    port = target.rfind("wss://", 0) == 0 ? "443" : target.rfind("ws://", 0) == 0 ? "80" : "";
  if (port.empty())
    return "'" + target + "' names no port";
  const std::string where = host + ":" + port;
  try {
    boost::asio::io_context io;
    boost::asio::ip::tcp::resolver resolver(io);
    boost::asio::ip::tcp::socket socket(io);
    bool done = false;
    boost::system::error_code result;
    resolver.async_resolve(
        host, port,
        [&](const boost::system::error_code &ec,
            const boost::asio::ip::tcp::resolver::results_type &endpoints) {
          if (ec) {
            result = ec;
            done = true;
            return;
          }
          boost::asio::async_connect(
              socket, endpoints,
              [&](const boost::system::error_code &e, const boost::asio::ip::tcp::endpoint &) {
                result = e;
                done = true;
              });
        });
    io.run_for(timeout);
    if (!done)
      return where + " did not answer within " + std::to_string(timeout.count()) + " ms";
    if (result)
      return where + ": " + result.message();
    return std::string();
  } catch (const std::exception &e) {
    return where + ": " + e.what();
  }
#endif
}

std::string unmapped_address(const std::string &address) {
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
  return address;
#else
  boost::system::error_code ec;
  const boost::asio::ip::address a = boost::asio::ip::make_address(address, ec);
  if (ec || !a.is_v6() || !a.to_v6().is_v4_mapped())
    return address;
  return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, a.to_v6()).to_string();
#endif
}

std::string address_group(const std::string &address) {
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
  return address;
#else
  boost::system::error_code ec;
  const boost::asio::ip::address a = boost::asio::ip::make_address(address, ec);
  if (ec)
    return address;
  if (a.is_v4())
    return a.to_string();
  const boost::asio::ip::address_v6 v6 = a.to_v6();
  if (v6.is_v4_mapped())
    return boost::asio::ip::make_address_v4(boost::asio::ip::v4_mapped, v6).to_string();
  boost::asio::ip::address_v6::bytes_type b = v6.to_bytes();
  for (std::size_t i = 8; i < b.size(); ++i)
    b[i] = 0; // the /64: the interface identifier dropped, and the scope with it
  return boost::asio::ip::make_address_v6(b).to_string() + "/64";
#endif
}

std::string local_address_toward(const std::string &target) {
#if defined(__EMSCRIPTEN__) || defined(__wasi__)
  (void)target;
  return std::string();
#else
  std::string host, port;
  if (!split_target(target, host, port))
    return std::string();
  if (port.empty())
    port = "9"; // any port: a connected UDP socket sends nothing
  try {
    boost::asio::io_context io;
    boost::asio::ip::udp::resolver resolver(io);
    boost::system::error_code ec;
    const auto endpoints = resolver.resolve(host, port, ec);
    if (ec)
      return std::string();
    for (const auto &e : endpoints) {
      boost::asio::ip::udp::socket s(io);
      s.open(e.endpoint().protocol(), ec);
      if (ec)
        continue;
      s.connect(e.endpoint(), ec);
      if (ec)
        continue;
      const auto local = s.local_endpoint(ec);
      if (ec)
        continue;
      std::string a = local.address().to_string();
      if (valid_reported_address(a))
        return a;
    }
  } catch (const std::exception &) {
  }
  return std::string();
#endif
}

bool valid_reported_address(const std::string &address) noexcept {
  if (address.empty() || address.size() > 64)
    return false;
  for (const char c : address) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (!std::isalnum(u) && c != '.' && c != ':' && c != '%' && c != '_' && c != '-')
      return false;
  }
  return true;
}

} // namespace cvc

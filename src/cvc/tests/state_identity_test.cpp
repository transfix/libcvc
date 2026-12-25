/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The peer identity helpers (state_identity.h): the constant-time token compare, the room-token
// rule and the default device id.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cvc/state/state_identity.h>
#include <gtest/gtest.h>
#include <string>

namespace {

void set_env(const char *name, const char *value) {
#if defined(_WIN32)
  _putenv_s(name, value ? value : "");
#else
  if (value)
    setenv(name, value, 1);
  else
    unsetenv(name);
#endif
}

// Runs with CVC_DEVICE_ID unset, and puts back what was there.
class DeviceIdEnv : public ::testing::Test {
protected:
  void SetUp() override {
    if (const char *v = std::getenv("CVC_DEVICE_ID")) {
      _had = true;
      _saved = v;
    }
    set_env("CVC_DEVICE_ID", nullptr);
  }
  void TearDown() override { set_env("CVC_DEVICE_ID", _had ? _saved.c_str() : nullptr); }

private:
  bool _had = false;
  std::string _saved;
};

} // namespace

TEST(StateIdentity, ConstantTimeEqualComparesWholeStrings) {
  EXPECT_TRUE(cvc::constant_time_equal("", ""));
  EXPECT_TRUE(cvc::constant_time_equal("Bearer abc", "Bearer abc"));
  EXPECT_FALSE(cvc::constant_time_equal("Bearer abc", "Bearer abd"));
  EXPECT_FALSE(cvc::constant_time_equal("Bearer abc", "Bearer ab"));
  EXPECT_FALSE(cvc::constant_time_equal("", "x"));
}

TEST(StateIdentity, ARoomTokenFitsASubprotocol) {
  EXPECT_TRUE(cvc::valid_room_token("abcdefghijklmnop"));
  EXPECT_TRUE(cvc::valid_room_token("A-Z_0.9~a-z_0.9~"));
  EXPECT_TRUE(cvc::valid_room_token(std::string(256, 'x')));
  EXPECT_FALSE(cvc::valid_room_token("short")) << "under 16";
  EXPECT_FALSE(cvc::valid_room_token(std::string(257, 'x'))) << "over 256";
  for (const char *bad : {"abcdefghijklmnop q", "abcdefghijklmnop,q", "abcdefghijklmnop/q",
                          "abcdefghijklmnop=q", "abcdefghijklmnop\"q"})
    EXPECT_FALSE(cvc::valid_room_token(bad)) << bad;
}

TEST_F(DeviceIdEnv, TheDefaultDeviceIdIsStableHex) {
  const std::string id = cvc::default_device_id();
  ASSERT_EQ(id.size(), 32u) << "this test host has a machine id, host name or user";
  EXPECT_TRUE(std::all_of(id.begin(), id.end(), [](unsigned char c) {
    return std::isdigit(c) || (c >= 'a' && c <= 'f');
  })) << id;
  EXPECT_EQ(cvc::default_device_id(), id) << "the same on every call";
}

TEST(StateIdentity, ADeviceIdOnTheWireIsShortAndPlain) {
  EXPECT_TRUE(cvc::valid_device_id("0123456789abcdef0123456789abcdef"));
  EXPECT_TRUE(cvc::valid_device_id(std::string(64, 'a')));
  EXPECT_FALSE(cvc::valid_device_id(""));
  EXPECT_FALSE(cvc::valid_device_id(std::string(65, 'a')));
  EXPECT_FALSE(cvc::valid_device_id("abc def"));
}

TEST(StateIdentity, AScopedDeviceIdDiffersPerRelay) {
  const std::string dev = "0123456789abcdef0123456789abcdef";
  const std::string a = cvc::scoped_device_id(dev, "wss://one.example/cyprty-ws");
  ASSERT_EQ(a.size(), 32u);
  EXPECT_TRUE(cvc::valid_device_id(a));
  EXPECT_EQ(cvc::scoped_device_id(dev, "wss://one.example/cyprty-ws"), a) << "stable";
  EXPECT_NE(cvc::scoped_device_id(dev, "wss://two.example/cyprty-ws"), a)
      << "another relay sees another id";
  EXPECT_NE(a, dev);
  EXPECT_EQ(cvc::scoped_device_id("", "wss://one.example/cyprty-ws"), "");
}

TEST_F(DeviceIdEnv, CvcDeviceIdOverridesIt) {
  set_env("CVC_DEVICE_ID", "0123456789abcdef0123456789abcdef");
  EXPECT_EQ(cvc::default_device_id(), "0123456789abcdef0123456789abcdef");
}

// A relay's guest password (docs/roadmap/ARISRV_IDENTITY.md, ID2): text a person types, and the
// bearer a client sends for it, a hash that fits a room token's slot on both transports.
TEST(StateIdentity, AGuestPasswordGoesAsAHashThatFitsTheTokenSlot) {
  EXPECT_TRUE(cvc::valid_guest_password("correct horse battery staple"));
  EXPECT_TRUE(cvc::valid_guest_password("p\xC3\xA4ss")); // UTF-8 is text
  EXPECT_TRUE(cvc::valid_guest_password(std::string(256, 'x')));
  EXPECT_FALSE(cvc::valid_guest_password(""));
  EXPECT_FALSE(cvc::valid_guest_password(std::string(257, 'x')));
  EXPECT_FALSE(cvc::valid_guest_password("a\tb"));
  EXPECT_FALSE(cvc::valid_guest_password("a\x7F"));
  const std::string b = cvc::guest_password_bearer("correct horse battery staple");
  EXPECT_EQ(b.size(), 64u);
  EXPECT_TRUE(std::all_of(b.begin(), b.end(), [](char c) {
    return std::isdigit(static_cast<unsigned char>(c)) || (c >= 'a' && c <= 'f');
  }));
  EXPECT_TRUE(cvc::valid_bearer_token(b));
  EXPECT_TRUE(cvc::valid_room_token(b));
  EXPECT_EQ(b, cvc::guest_password_bearer("correct horse battery staple"));
  EXPECT_NE(b, cvc::guest_password_bearer("correct horse battery stapl"));
  EXPECT_EQ(b.find("horse"), std::string::npos);
}

TEST(StateIdentity, SplitTargetTakesBracketedIpv6) {
  std::string host, port;
  ASSERT_TRUE(cvc::split_target("[::]:7702", host, port));
  EXPECT_EQ(host, "::");
  EXPECT_EQ(port, "7702");
  ASSERT_TRUE(cvc::split_target("ws://[2001:db8::1]:7702/room", host, port));
  EXPECT_EQ(host, "2001:db8::1");
  EXPECT_EQ(port, "7702");
  ASSERT_TRUE(cvc::split_target("ipv6:[::1]:50051", host, port));
  EXPECT_EQ(host, "::1");
  EXPECT_EQ(port, "50051");
  ASSERT_TRUE(cvc::split_target("[::1]", host, port));
  EXPECT_EQ(host, "::1");
  EXPECT_EQ(port, "");
  ASSERT_TRUE(cvc::split_target("0.0.0.0:7702", host, port));
  EXPECT_EQ(host, "0.0.0.0");
  EXPECT_EQ(port, "7702");
  ASSERT_TRUE(cvc::split_target("relay.example.org", host, port));
  EXPECT_EQ(host, "relay.example.org");
  EXPECT_EQ(port, "");
  EXPECT_FALSE(cvc::split_target("[::1", host, port));
  EXPECT_FALSE(cvc::split_target(":7702", host, port));
  // Only ":port" may follow a bracket, and a port is a number from 0 to 65535.
  for (const char *bad : {"[::1:7702", "[::1]7702", "[::1]x:7702", "[::1]:70000", "[::1]:x",
                          "127.0.0.1:65536", "127.0.0.1:12a", "127.0.0.1:-1", "h:000001"})
    EXPECT_FALSE(cvc::split_target(bad, host, port)) << bad;
  ASSERT_TRUE(cvc::split_target("127.0.0.1:65535", host, port));
  EXPECT_EQ(port, "65535");
  // RFC 6874: a URL's zone id has its "%" as "%25".
  ASSERT_TRUE(cvc::split_target("ws://[fe80::1%25eth0]:7702/", host, port));
  EXPECT_EQ(host, "fe80::1%eth0");
  EXPECT_EQ(port, "7702");
}

#if !defined(__EMSCRIPTEN__) && !defined(__wasi__)
TEST(StateIdentity, AMappedAddressIsItsIpv4Address) {
  EXPECT_EQ(cvc::unmapped_address("::ffff:203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(cvc::unmapped_address("::FFFF:127.0.0.1"), "127.0.0.1");
  EXPECT_EQ(cvc::unmapped_address("203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(cvc::unmapped_address("2001:db8::1"), "2001:db8::1");
  EXPECT_EQ(cvc::unmapped_address("not an address"), "not an address");
}

TEST(StateIdentity, AnAddressGroupIsIpv4OrAnIpv6Slash64) {
  EXPECT_EQ(cvc::address_group("203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(cvc::address_group("2001:db8:1:2::7"), "2001:db8:1:2::/64");
  EXPECT_EQ(cvc::address_group("2001:DB8:1:2:ffff:ffff:ffff:ffff"), "2001:db8:1:2::/64");
  EXPECT_NE(cvc::address_group("2001:db8:1:3::7"), cvc::address_group("2001:db8:1:2::7"));
  EXPECT_EQ(cvc::address_group("::ffff:203.0.113.7"), "203.0.113.7");
  EXPECT_EQ(cvc::address_group("fe80::1%1"), "fe80::/64");
  EXPECT_EQ(cvc::address_group("::1"), "::/64");
  EXPECT_EQ(cvc::address_group(""), "");
  EXPECT_EQ(cvc::address_group("guest"), "guest");
}
#endif

#if !defined(__EMSCRIPTEN__) && !defined(__wasi__)
// arigl's world link asks it before its session dials (ARIADNE_WORLDS.md section 18.11), so a
// relay that does not answer costs no frame. A refused port says so, with why.
TEST(StateIdentity, TcpAnswersSaysWhyATargetDoesNot) {
  EXPECT_NE(cvc::tcp_answers("grpc://127.0.0.1", std::chrono::milliseconds(500)), "") << "no port";
  EXPECT_NE(cvc::tcp_answers("[::1", std::chrono::milliseconds(500)), "") << "not a target";
  // Windows tries a refused loopback port again for about 2 s before it says so.
  const std::string why = cvc::tcp_answers("grpc://127.0.0.1:1", std::chrono::milliseconds(8000));
  EXPECT_NE(why, "") << "port 1 takes no connection here";
  EXPECT_NE(why.find("127.0.0.1:1"), std::string::npos) << why;
  EXPECT_EQ(why.find("did not answer"), std::string::npos) << "refused, not timed out: " << why;
}
#endif

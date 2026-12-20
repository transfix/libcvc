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

// client_registry (docs/roadmap/ARISRV_IDENTITY.md, ID1): the client id, the connection log and
// its active flags, the caps, usernames, and what it writes into the tree.

#include <cvc/ariadne/conference/client_registry.h>
#include <cvc/ariadne/conference/room_intrinsics.h> // room_participant_path
#include <cvc/ariadne/conference/room_net.h>        // room_device_tag
#include <cvc/core/app.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/exceptions.h> // field
#include <cvc/state/state_link_stats.h>
#include <filesystem>
#include <gtest/gtest.h>
#include <random>
#include <string>
#include <vector>

namespace conf = cvc::ariadne::conference;
namespace se = cvc::state_exec;
using reg_t = conf::client_registry;

namespace {

reg_t::options opts(std::size_t max_clients = 4096, std::size_t max_connections = 32) {
  reg_t::options o;
  o.room = "r";
  o.salt = "test-salt";
  o.max_clients = max_clients;
  o.max_connections = max_connections;
  return o;
}

// An accepted, identified link: a relay's connection to the client PID.
cvc::state_link_report link(std::uint64_t serial, const std::string &pid,
                            const std::string &device = "dev-1",
                            const std::string &peer = "ipv4:203.0.113.7:50123",
                            const std::string &local = "192.168.1.20") {
  cvc::state_link_report r;
  r.transport = "grpc";
  r.connection = serial;
  r.remote_node_id = pid;
  r.remote_device_id = device;
  r.remote_address = peer;
  r.remote_local_address = local;
  r.accepted = true;
  r.holds_id = true;
  return r;
}

std::string value_at(cvc::app &app, const std::string &path) {
  cvc::state *n = app.root().findDescendant(path);
  return n ? n->value() : std::string("<absent>");
}

std::string str_field(const se::value_t &v, const std::string &key) {
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    return "<not a dict>";
  for (const auto &[k, x] : **d)
    if (k == key) {
      if (const std::string *s = std::get_if<std::string>(&x.v))
        return *s;
      if (const bool *b = std::get_if<bool>(&x.v))
        return *b ? "true" : "false";
      return "<other>";
    }
  return "<missing>";
}

} // namespace

TEST(ClientRegistry, TheIdIsTheDeviceAndAddressesAreItsFallback) {
  reg_t reg(opts());
  const std::string a = reg.client_id("dev-1", "10.0.0.2", "203.0.113.7");
  EXPECT_EQ(a.size(), 32u);
  // Another network: the same device is the same client (D1).
  EXPECT_EQ(a, reg.client_id("dev-1", "192.168.5.9", "198.51.100.1"));
  EXPECT_NE(a, reg.client_id("dev-2", "10.0.0.2", "203.0.113.7"));
  // No device id: the addresses are hashed instead, and differ from any device's id.
  const std::string b = reg.client_id("", "10.0.0.2", "203.0.113.7");
  EXPECT_NE(a, b);
  EXPECT_NE(b, reg.client_id("", "10.0.0.3", "203.0.113.7"));
  EXPECT_NE(b, reg.client_id("", "10.0.0.2", "203.0.113.8"));
  // The fields can't run into each other.
  EXPECT_NE(reg.client_id("", "1.2", "3.4"), reg.client_id("", "1.23", ".4"));
  // IPv4 fallback ids are what they were before IPv6 grouping: the hash, worked out by hand.
  EXPECT_EQ(b, "c5a0b716f8652968ad2450dc0da20a79");
  // A public IPv6 address counts as its /64: a host moving within it (privacy addresses) keeps
  // its id.
  const std::string v6 = reg.client_id("", "fd00::7", "2001:db8:1:2::7");
  EXPECT_EQ(v6, reg.client_id("", "fd00::7", "2001:db8:1:2:ffff::1"));
  EXPECT_NE(v6, reg.client_id("", "fd00::7", "2001:db8:1:3::7"));
  // The local address stays whole: two devices on one IPv6 LAN, behind one /64, are two clients.
  EXPECT_NE(reg.client_id("", "2001:db8:1:2::a", "2001:db8:1:2::a"),
            reg.client_id("", "2001:db8:1:2::b", "2001:db8:1:2::b"));
  // A dual-stack listener's IPv4 peer is its IPv4 address.
  EXPECT_EQ(b, reg.client_id("", "10.0.0.2", "::ffff:203.0.113.7"));
  EXPECT_EQ(b, reg.client_id("", "::ffff:10.0.0.2", "203.0.113.7"));
  // Another salt (another relay, or a restart) gives another id.
  reg_t::options o = opts();
  o.salt = "other";
  EXPECT_NE(a, reg_t(o).client_id("dev-1", "10.0.0.2", "203.0.113.7"));
  // A random salt when none is given.
  reg_t::options r1 = opts(), r2 = opts();
  r1.salt.clear();
  r2.salt.clear();
  EXPECT_NE(reg_t(r1).client_id("dev-1", "", ""), reg_t(r2).client_id("dev-1", "", ""));
}

TEST(ClientRegistry, AConnectionOpensAtItsHelloAndClosesWhenItGoes) {
  reg_t reg(opts());
  // A dialed link, and one that has not sent its Hello, are not clients.
  cvc::state_link_report dialed = link(1, "relay2");
  dialed.accepted = false;
  cvc::state_link_report early = link(2, "");
  reg.update({dialed, early}, 1.0, "2026-11-16T00:00:01Z");
  EXPECT_TRUE(reg.records().empty());

  reg.update({link(3, "bob")}, 2.0, "2026-11-16T00:00:02Z");
  ASSERT_EQ(reg.records().size(), 1u);
  const std::string id = reg.identity_key("bob");
  EXPECT_EQ(id, reg.client_id("dev-1", "", ""));
  const reg_t::record *rec = reg.find(id);
  ASSERT_NE(rec, nullptr);
  EXPECT_TRUE(rec->active);
  EXPECT_EQ(rec->username, "guest-" + id.substr(1, 4));
  EXPECT_EQ(id.front(), 'c');
  EXPECT_TRUE(cvc::state::isValidStateName(id));
  EXPECT_EQ(rec->first_seen, "2026-11-16T00:00:02Z");
  ASSERT_EQ(rec->connections.size(), 1u);
  const reg_t::connection &c = rec->connections.front();
  EXPECT_EQ(c.pid, "bob");
  EXPECT_EQ(c.transport, "grpc");
  EXPECT_EQ(c.public_address, "203.0.113.7"); // without the scheme and the port
  EXPECT_EQ(c.local_address, "192.168.1.20");
  EXPECT_EQ(c.opened, "2026-11-16T00:00:02Z");
  EXPECT_TRUE(c.active);
  EXPECT_TRUE(c.closed.empty());

  // A later pass with it still there changes nothing but when it was last seen.
  reg.update({link(3, "bob")}, 3.0, "2026-11-16T00:00:03Z");
  EXPECT_EQ(reg.find(id)->connections.size(), 1u);
  EXPECT_EQ(reg.find(id)->last_seen, "2026-11-16T00:00:03Z");

  reg.update({}, 4.0, "2026-11-16T00:00:04Z");
  rec = reg.find(id);
  ASSERT_NE(rec, nullptr); // kept after it leaves
  EXPECT_FALSE(rec->active);
  EXPECT_FALSE(rec->connections.front().active);
  EXPECT_EQ(rec->connections.front().closed, "2026-11-16T00:00:04Z");
  EXPECT_TRUE(reg.identity_key("bob").empty());
  EXPECT_EQ(reg.record_of("bob"), nullptr);
}

TEST(ClientRegistry, AReturningClientKeepsItsRecordAndName) {
  reg_t reg(opts());
  reg.update({link(1, "bob")}, 1.0, "t1");
  reg_t::refusal why;
  ASSERT_TRUE(reg.set_username("bob", "Bob", 1.0, why)) << why.message;
  reg.update({}, 2.0, "t2");
  // The same device from another network, under another pid.
  reg.update({link(2, "bob2", "dev-1", "ipv4:198.51.100.1:4000", "10.9.9.9")}, 3.0, "t3");
  const reg_t::record *rec = reg.record_of("bob2");
  ASSERT_NE(rec, nullptr);
  EXPECT_EQ(rec->username, "Bob");
  EXPECT_EQ(rec->first_seen, "t1");
  ASSERT_EQ(rec->connections.size(), 2u);
  EXPECT_FALSE(rec->connections[0].active);
  EXPECT_TRUE(rec->connections[1].active);
  EXPECT_EQ(rec->connections[1].public_address, "198.51.100.1");
  EXPECT_EQ(rec->connections[1].seq, rec->connections[0].seq + 1);
}

TEST(ClientRegistry, AReturningClientWhoseNameWasTakenGetsASuffix) {
  reg_t reg(opts());
  reg_t::refusal why;
  reg.update({link(1, "a", "dev-a")}, 1.0, "t1");
  ASSERT_TRUE(reg.set_username("a", "ana", 1.0, why));
  reg.update({}, 2.0, "t2");
  reg.update({link(2, "b", "dev-b")}, 3.0, "t3");
  ASSERT_TRUE(reg.set_username("b", "ana", 3.0, why)) << why.message; // a has left
  reg.update({link(2, "b", "dev-b"), link(3, "a2", "dev-a")}, 4.0, "t4");
  EXPECT_EQ(reg.record_of("b")->username, "ana");
  EXPECT_EQ(reg.record_of("a2")->username, "ana-2");
}

TEST(ClientRegistry, TheLogAndTheRecordsAreCapped) {
  reg_t reg(opts(/*max_clients=*/2, /*max_connections=*/3));
  for (std::uint64_t i = 1; i <= 5; ++i) {
    reg.update({link(i, "bob")}, double(i), "t" + std::to_string(i));
    reg.update({}, double(i) + 0.5, "c" + std::to_string(i));
  }
  const reg_t::record *rec = reg.find(reg.client_id("dev-1", "", ""));
  ASSERT_NE(rec, nullptr);
  ASSERT_EQ(rec->connections.size(), 3u); // the newest three
  EXPECT_EQ(rec->connections.front().seq, 3u);
  EXPECT_EQ(rec->connections.back().seq, 5u);
  EXPECT_EQ(reg.records().size(), 1u); // one record, however often it reconnects

  // Two more clients, both gone by the next: the one seen longest ago is dropped.
  reg.update({link(10, "c", "dev-c")}, 10.0, "t10");
  reg.update({}, 11.0, "t11");
  reg.update({link(12, "d", "dev-d")}, 12.0, "t12");
  EXPECT_EQ(reg.records().size(), 2u);
  EXPECT_EQ(reg.find(reg.client_id("dev-1", "", "")), nullptr); // bob, seen at 5.0
  EXPECT_NE(reg.find(reg.client_id("dev-c", "", "")), nullptr);
  EXPECT_NE(reg.find(reg.client_id("dev-d", "", "")), nullptr);

  // An active record is never dropped: the cap bounds the ones that have left.
  reg_t busy(opts(/*max_clients=*/1));
  busy.update({link(1, "x", "dev-x"), link(2, "y", "dev-y")}, 1.0, "t");
  EXPECT_EQ(busy.records().size(), 2u);
}

TEST(ClientRegistry, UsernamesAreCleanedAndUnique) {
  std::string out;
  EXPECT_TRUE(reg_t::clean_username("  ana  ", out));
  EXPECT_EQ(out, "ana");
  EXPECT_TRUE(reg_t::clean_username("Jos\xC3\xA9", out)); // UTF-8 is fine
  EXPECT_EQ(out, "Jos\xC3\xA9");
  EXPECT_FALSE(reg_t::clean_username("", out));
  EXPECT_FALSE(reg_t::clean_username("   ", out));
  EXPECT_TRUE(reg_t::clean_username(std::string(32, 'a'), out));
  EXPECT_FALSE(reg_t::clean_username(std::string(33, 'a'), out));
  EXPECT_FALSE(reg_t::clean_username("a\nb", out));         // C0 control
  EXPECT_FALSE(reg_t::clean_username("a\x7F", out));        // DEL
  EXPECT_FALSE(reg_t::clean_username("a\xC2\x85", out));    // C1 control (NEL)
  EXPECT_FALSE(reg_t::clean_username("a\xC3", out));        // cut off
  EXPECT_FALSE(reg_t::clean_username("a\xC0\xAF", out));    // overlong
  EXPECT_FALSE(reg_t::clean_username("\xED\xA0\x80", out)); // a surrogate

  reg_t reg(opts());
  reg.update({link(1, "a", "dev-a"), link(2, "b", "dev-b")}, 1.0, "t");
  reg_t::refusal why;
  EXPECT_FALSE(reg.set_username("nobody", "x", 1.0, why));
  EXPECT_EQ(why.code, "unavailable");
  EXPECT_FALSE(reg.set_username("a", "a\tb", 1.0, why));
  EXPECT_EQ(why.code, "invalid");
  ASSERT_TRUE(reg.set_username("a", "Ana", 1.0, why));
  // Taken by another active client, in any case: refused, or with a suffix when asked.
  EXPECT_FALSE(reg.set_username("b", "ana", 1.0, why));
  EXPECT_EQ(why.code, "invalid");
  EXPECT_NE(why.message.find("taken"), std::string::npos);
  ASSERT_TRUE(reg.set_username("b", "ana", 1.0, why, /*make_unique=*/true));
  EXPECT_EQ(reg.record_of("b")->username, "ana-2");
  // A client may change the case of its own name.
  EXPECT_TRUE(reg.set_username("a", "ANA", 1.0, why));
  EXPECT_EQ(reg.record_of("a")->username, "ANA");
  // The suffix still fits in 32 bytes, and never splits a UTF-8 sequence.
  const std::string longname = std::string(30, 'x') + "\xC3\xA9"; // 32 bytes
  ASSERT_TRUE(reg.set_username("a", longname, 2.0, why)) << why.message;
  ASSERT_TRUE(reg.set_username("b", longname, 2.0, why, true)) << why.message;
  EXPECT_EQ(reg.record_of("b")->username, std::string(30, 'x') + "-2");
}

TEST(ClientRegistry, RenamesAreRateLimited) {
  reg_t reg(opts());
  reg.update({link(1, "a")}, 0.0, "t");
  reg_t::refusal why;
  for (int i = 0; i < 4; ++i)
    ASSERT_TRUE(reg.set_username("a", "n" + std::to_string(i), 1.0 + i, why)) << i;
  EXPECT_FALSE(reg.set_username("a", "n9", 5.0, why));
  EXPECT_EQ(why.code, "rate_limited");
  // Asking for the name it has is not a rename.
  EXPECT_TRUE(reg.set_username("a", "n3", 5.0, why));
  // A minute after the first, one more.
  EXPECT_TRUE(reg.set_username("a", "n9", 61.5, why)) << why.message;
}

TEST(ClientRegistry, APidFollowsTheLinkThatHoldsIt) {
  reg_t reg(opts());
  cvc::state_link_report first = link(1, "bob", "dev-1");
  reg.update({first}, 1.0, "t1");
  EXPECT_EQ(reg.identity_key("bob"), reg.client_id("dev-1", "", ""));
  // Another device claims bob and takes it over (its holder went quiet).
  first.holds_id = false;
  cvc::state_link_report second = link(2, "bob", "dev-2");
  reg.update({first, second}, 2.0, "t2");
  EXPECT_EQ(reg.identity_key("bob"), reg.client_id("dev-2", "", ""));
  // A pid no link holds has no client.
  second.holds_id = false;
  reg.update({first, second}, 3.0, "t3");
  EXPECT_TRUE(reg.identity_key("bob").empty());
}

TEST(ClientRegistry, AVerifiedDeviceGetsItsRoomTag) {
  reg_t reg(opts());
  cvc::state_link_report r = link(1, "bob", "dev-1");
  reg.update({r}, 1.0, "t");
  EXPECT_FALSE(reg.record_of("bob")->verified);
  EXPECT_TRUE(reg.record_of("bob")->device.empty());
  r.device_verified = true; // its proof came after the Hello
  reg.update({r}, 2.0, "t");
  EXPECT_TRUE(reg.record_of("bob")->verified);
  EXPECT_EQ(reg.record_of("bob")->device, conf::room_device_tag("r", "dev-1"));

  const se::value_t who = reg.whoami("bob");
  EXPECT_EQ(str_field(who, "client_id"), reg.identity_key("bob"));
  EXPECT_EQ(str_field(who, "username"), reg.record_of("bob")->username);
  EXPECT_EQ(str_field(who, "verified"), "true");
  EXPECT_EQ(str_field(who, "device"), conf::room_device_tag("r", "dev-1"));
  EXPECT_EQ(str_field(who, "admin"), "false");
  EXPECT_TRUE(std::holds_alternative<std::monostate>(reg.whoami("nobody").v));
}

TEST(ClientRegistry, ItWritesTheNameAndMirrorsTheRecordsPrivately) {
  cvc::app app;
  reg_t reg(opts(/*max_clients=*/4096, /*max_connections=*/2));
  reg.update({link(1, "bob")}, 1.0, "t1");
  reg_t::refusal why;
  ASSERT_TRUE(reg.set_username("bob", "Bob", 1.0, why));
  reg.write(app, {"bob"});
  const std::string name = conf::room_participant_path("r", "bob") + ".profile.name";
  EXPECT_EQ(value_at(app, name), "Bob");
  // A pid that isn't present gets no name written.
  reg.update({link(1, "bob"), link(2, "eve", "dev-e")}, 2.0, "t2");
  reg.write(app, {"bob"});
  EXPECT_EQ(value_at(app, conf::room_participant_path("r", "eve") + ".profile.name"), "<absent>");

  const std::string id = reg.identity_key("bob");
  const std::string base = std::string(reg_t::kRoot) + "." + id;
  EXPECT_EQ(value_at(app, base + ".username"), "Bob");
  EXPECT_EQ(value_at(app, base + ".active"), "1");
  EXPECT_EQ(value_at(app, base + ".verified"), "0");
  EXPECT_EQ(value_at(app, base + ".first_seen"), "t1");
  EXPECT_EQ(value_at(app, base + ".connections.n1.pid"), "bob");
  EXPECT_EQ(value_at(app, base + ".connections.n1.public"), "203.0.113.7");
  EXPECT_EQ(value_at(app, base + ".connections.n1.local"), "192.168.1.20");
  EXPECT_EQ(value_at(app, base + ".connections.n1.active"), "1");

  // A client's own write is overwritten by the next pass.
  app.root()(name).value("Mallory");
  reg.write(app, {"bob"});
  EXPECT_EQ(value_at(app, name), "Bob");

  // It leaves, and comes back twice: its log keeps two, and the one trimmed leaves the tree.
  reg.update({}, 3.0, "t3");
  reg.write(app, {});
  EXPECT_EQ(value_at(app, base + ".active"), "0");
  EXPECT_EQ(value_at(app, base + ".connections.n1.closed"), "t3");
  EXPECT_EQ(value_at(app, base + ".connections.n1.active"), "0");
  reg.update({link(3, "bob")}, 4.0, "t4");
  reg.update({}, 5.0, "t5");
  reg.update({link(4, "bob")}, 6.0, "t6");
  reg.write(app, {"bob"});
  EXPECT_EQ(value_at(app, base + ".connections.n1.pid"), "<absent>");
  EXPECT_EQ(value_at(app, base + ".connections.n2.closed"), "t5");
  EXPECT_EQ(value_at(app, base + ".connections.n3.active"), "1");
}

TEST(ClientRegistry, AnEvictedRecordLeavesTheTree) {
  cvc::app app;
  reg_t reg(opts(/*max_clients=*/1));
  reg.update({link(1, "a", "dev-a")}, 1.0, "t1");
  reg.update({}, 2.0, "t2");
  reg.write(app, {});
  const std::string a = std::string(reg_t::kRoot) + "." + reg.client_id("dev-a", "", "");
  EXPECT_EQ(value_at(app, a + ".active"), "0");
  reg.update({link(2, "b", "dev-b")}, 3.0, "t3");
  reg.write(app, {"b"});
  EXPECT_EQ(value_at(app, a + ".active"), "<absent>");
  EXPECT_EQ(
      value_at(app, std::string(reg_t::kRoot) + "." + reg.client_id("dev-b", "", "") + ".active"),
      "1");
}

TEST(ClientRegistry, AddressHostDropsTheSchemeBracketsAndPort) {
  EXPECT_EQ(reg_t::address_host("ipv4:127.0.0.1:50051"), "127.0.0.1");
  EXPECT_EQ(reg_t::address_host("ipv6:[::1]:50051"), "::1");
  EXPECT_EQ(reg_t::address_host("ipv6:%5B::1%5D:50051"), "::1");
  EXPECT_EQ(reg_t::address_host("203.0.113.7:8080"), "203.0.113.7");
  EXPECT_EQ(reg_t::address_host("[2001:db8::1]:443"), "2001:db8::1");
  EXPECT_EQ(reg_t::address_host("2001:db8::1"), "2001:db8::1");
  EXPECT_EQ(reg_t::address_host("ipv6:%5Bfe80::1%25eth0%5D:1"), "fe80::1%eth0");
  EXPECT_EQ(reg_t::address_host(""), "");
  // A dual-stack listener's IPv4 peer, from gRPC or written bare.
  EXPECT_EQ(reg_t::address_host("ipv6:%5B::ffff:203.0.113.7%5D:5000"), "203.0.113.7");
  EXPECT_EQ(reg_t::address_host("[::FFFF:127.0.0.1]:5000"), "127.0.0.1");
  EXPECT_EQ(reg_t::address_host("::ffff:203.0.113.7"), "203.0.113.7");
}

TEST(ClientRegistry, UtcIsoIsToTheSecond) {
  const auto epoch = std::chrono::system_clock::from_time_t(0);
  EXPECT_EQ(reg_t::utc_iso(epoch), "1970-01-01T00:00:00Z");
  EXPECT_EQ(reg_t::utc_iso(epoch + std::chrono::seconds(86400 + 3661)), "1970-01-02T01:01:01Z");
}

// -------- ID3: rcon's elevation, bans, an admin's rename and limits, the admin's views --------

TEST(ClientRegistry, RconElevatesOneConnectionUntilItGoes) {
  reg_t reg(opts());
  cvc::state_link_report a = link(1, "bob");
  reg.update({a}, 1.0, "t1");
  EXPECT_FALSE(reg.is_admin("bob"));
  EXPECT_FALSE(reg.set_admin("nobody", true));
  ASSERT_TRUE(reg.set_admin("bob", true));
  EXPECT_TRUE(reg.is_admin("bob"));
  EXPECT_EQ(str_field(reg.whoami("bob"), "admin"), "true");
  // A new connection of the same client must log in again.
  reg.update({}, 2.0, "t2");
  reg.update({link(2, "bob")}, 3.0, "t3");
  EXPECT_FALSE(reg.is_admin("bob"));
  // A takeover by another link drops it too.
  ASSERT_TRUE(reg.set_admin("bob", true));
  cvc::state_link_report old = link(2, "bob");
  old.holds_id = false;
  reg.update({old, link(3, "bob", "dev-2")}, 4.0, "t4");
  EXPECT_FALSE(reg.is_admin("bob"));
  // And a logout.
  ASSERT_TRUE(reg.set_admin("bob", true));
  ASSERT_TRUE(reg.set_admin("bob", false));
  EXPECT_FALSE(reg.is_admin("bob"));
}

TEST(ClientRegistry, TheHolderIsWhatRconChecks) {
  reg_t reg(opts());
  cvc::state_link_report r = link(1, "bob", "dev-1", "ipv4:198.51.100.4:999");
  r.secure = true;
  reg.update({r}, 1.0, "t");
  reg_t::holder h;
  ASSERT_TRUE(reg.holder_of("bob", h));
  EXPECT_EQ(h.public_address, "198.51.100.4");
  EXPECT_TRUE(h.secure);
  EXPECT_FALSE(reg.holder_of("nobody", h));
  reg.note_rcon_failure("bob");
  reg.note_rcon_failure("bob");
  EXPECT_EQ(reg.record_of("bob")->rcon_failures, 2u);
}

TEST(ClientRegistry, ABannedClientIsClosedAtEachConnection) {
  reg_t reg(opts());
  reg.update({link(1, "bob")}, 1.0, "t1");
  const std::string id = reg.identity_key("bob");
  const std::vector<reg_t::link_ref> open = reg.links_of(id);
  ASSERT_EQ(open.size(), 1u);
  EXPECT_EQ(open[0].transport, "grpc");
  EXPECT_EQ(open[0].connection, 1u);
  EXPECT_EQ(reg.links_of("bob").size(), 1u); // by pid too
  EXPECT_TRUE(reg.links_of("nobody").empty());
  EXPECT_FALSE(reg.ban("cnobody", true));
  ASSERT_TRUE(reg.ban(id, true));
  EXPECT_TRUE(reg.take_banned_links().empty()); // the relay closes the open ones itself
  reg.update({}, 2.0, "t2");
  reg.update({link(2, "bob")}, 3.0, "t3"); // it comes back
  const std::vector<reg_t::link_ref> kick = reg.take_banned_links();
  ASSERT_EQ(kick.size(), 1u);
  EXPECT_EQ(kick[0].connection, 2u);
  EXPECT_TRUE(reg.take_banned_links().empty());
  ASSERT_TRUE(reg.ban(id, false));
  reg.update({}, 4.0, "t4");
  reg.update({link(3, "bob")}, 5.0, "t5");
  EXPECT_TRUE(reg.take_banned_links().empty());
}

namespace {
// The strings of a list value, in order.
std::vector<std::string> str_list(const se::value_t &v, const std::string &key) {
  std::vector<std::string> out;
  const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v);
  if (!d || !*d)
    return out;
  for (const auto &[k, x] : **d)
    if (k == key)
      if (const se::list_ptr *l = std::get_if<se::list_ptr>(&x.v); l && *l)
        for (const se::value_t &e : **l)
          if (const std::string *str = std::get_if<std::string>(&e.v))
            out.push_back(*str);
  return out;
}

reg_t::client_info nmdc_client(const std::string &tag = "<DC++ V:0.868>") {
  reg_t::client_info c;
  c.kind = "nmdc";
  c.version = tag;
  c.capabilities = {"chat", "chat.dm", "files.search", "files.transfer"};
  return c;
}
} // namespace

// A program's connection (ID5b: an NMDC client on the net engine or on the program's own
// sockets) has no Hello and no pid: it opens under the program's key in the record of its
// addresses' client id, survives update() passes that never report it, takes its protocol's nick
// as its username (up to NMDC's 64 bytes, never suffixed), keeps where it is, and closes when the
// program says so.
TEST(ClientRegistry, AProgramsConnectionIsRecordedWithoutAHello) {
  cvc::app app;
  reg_t reg(opts());
  reg_t::refusal why;
  reg_t::geo_info geo;
  geo.country = "US";
  geo.region = "TX";
  geo.city = "Austin";
  const std::string id = reg.open_engine("nmdc:41", "nmdc", "ipv4:198.51.100.9:41234", "",
                                         nmdc_client(), geo, 1.0, "t1", why);
  ASSERT_FALSE(id.empty()) << why.message;
  EXPECT_EQ(id, reg.client_id("", "", "198.51.100.9")) << "the address fallback";
  const reg_t::record *rec = reg.find(id);
  ASSERT_NE(rec, nullptr);
  EXPECT_TRUE(rec->active);
  ASSERT_EQ(rec->connections.size(), 1u);
  EXPECT_TRUE(rec->connections[0].engine);
  EXPECT_EQ(rec->connections[0].key, "nmdc:41");
  EXPECT_EQ(rec->connections[0].pid, "");
  EXPECT_EQ(rec->connections[0].transport, "nmdc");
  EXPECT_EQ(rec->connections[0].public_address, "198.51.100.9");
  EXPECT_EQ(rec->connections[0].geo.city, "Austin");
  EXPECT_EQ(rec->connections[0].geo.asn, "") << "GeoLite2 City has none";
  EXPECT_EQ(rec->client.kind, "nmdc");
  EXPECT_EQ(
      reg.open_engine("nmdc:41", "nmdc", "198.51.100.9", "", nmdc_client(), {}, 1.0, "t1", why),
      "");
  EXPECT_EQ(why.code, "invalid") << "a key already open";
  EXPECT_EQ(reg.open_engine("no key", "nmdc", "198.51.100.9", "", {}, {}, 1.0, "t1", why), "");
  EXPECT_EQ(why.code, "invalid") << "a key is [A-Za-z0-9._:-]";
  EXPECT_EQ(reg.open_engine("nmdc:42", "No Name", "198.51.100.9", "", {}, {}, 1.0, "t1", why), "");
  EXPECT_EQ(why.code, "invalid") << "a transport is a short lowercase name";

  // The transports' passes don't report it, and leave it open.
  reg.update({link(1, "bob")}, 2.0, "t2");
  reg.update({}, 3.0, "t3");
  EXPECT_TRUE(reg.find(id)->active);

  // Its nick is its username: up to 64 bytes, unique among the active clients, never suffixed.
  ASSERT_TRUE(reg.name_engine("nmdc:41", "  nmdcuser ", why)) << why.message;
  EXPECT_EQ(reg.find(id)->username, "nmdcuser");
  const std::string long_nick(64, 'n');
  ASSERT_TRUE(reg.name_engine("nmdc:41", long_nick, why)) << "NMDC's nicks are up to 64";
  EXPECT_FALSE(reg.name_engine("nmdc:41", long_nick + "n", why));
  EXPECT_EQ(why.code, "invalid");
  ASSERT_TRUE(reg.name_engine("nmdc:41", "nmdcuser", why));
  reg.update({link(2, "carol")}, 4.0, "t4");
  ASSERT_TRUE(reg.set_username("carol", "carol", 4.0, why)) << why.message;
  EXPECT_FALSE(reg.name_engine("nmdc:41", "carol", why));
  EXPECT_EQ(why.code, "invalid") << "another active client has it";
  EXPECT_EQ(reg.find(id)->username, "nmdcuser") << "refused, not suffixed";
  EXPECT_FALSE(reg.name_engine("nmdc:41", "  ", why));
  EXPECT_EQ(why.code, "invalid");
  EXPECT_FALSE(reg.name_engine("nmdc:99", "x", why));
  EXPECT_EQ(why.code, "unavailable");
  EXPECT_FALSE(reg.set_username("carol", long_nick, 4.0, why)) << "a native name is still 32";

  // The private mirror has it, with its kind, capabilities and place.
  reg.write(app, {});
  const std::string base = std::string(reg_t::kRoot) + "." + id;
  EXPECT_EQ(value_at(app, base + ".username"), "nmdcuser");
  EXPECT_EQ(value_at(app, base + ".kind"), "nmdc");
  EXPECT_EQ(value_at(app, base + ".capabilities"), "chat,chat.dm,files.search,files.transfer");
  EXPECT_EQ(value_at(app, base + ".connections.n1.engine"), "1");
  EXPECT_EQ(value_at(app, base + ".connections.n1.key"), "nmdc:41");
  EXPECT_EQ(value_at(app, base + ".connections.n1.transport"), "nmdc");
  EXPECT_EQ(value_at(app, base + ".connections.n1.version"), "<DC++ V:0.868>");
  EXPECT_EQ(value_at(app, base + ".connections.n1.geo.city"), "Austin");
  EXPECT_EQ(value_at(app, base + ".connections.n1.geo.asn"), "<absent>");

  ASSERT_TRUE(reg.close_engine("nmdc:41", "t5"));
  EXPECT_FALSE(reg.close_engine("nmdc:41", "t5")) << "closed already";
  rec = reg.find(id);
  EXPECT_FALSE(rec->active);
  EXPECT_FALSE(rec->connections[0].active);
  EXPECT_EQ(rec->connections[0].closed, "t5");
  EXPECT_EQ(rec->client.kind, "nmdc") << "the last connection's, once none is open";
}

// server.kick reaches a program's connection through links_of, by its key (which the relay hands
// the program's closer), and a banned client is refused at its next accept.
TEST(ClientRegistry, ProgramsConnectionsAreKickedAndBannedLikeTheRest) {
  reg_t reg(opts());
  reg_t::refusal why;
  const std::string id =
      reg.open_engine("asyncio:7", "nmdcs", "203.0.113.50", "", nmdc_client(), {}, 1.0, "t1", why);
  ASSERT_FALSE(id.empty());
  const std::vector<reg_t::link_ref> open = reg.links_of(id);
  ASSERT_EQ(open.size(), 1u);
  EXPECT_EQ(open[0].transport, "nmdcs");
  EXPECT_EQ(open[0].connection, 0u);
  EXPECT_EQ(open[0].key, "asyncio:7");
  ASSERT_TRUE(reg.ban(id, true));
  ASSERT_TRUE(reg.close_engine("asyncio:7", "t2")); // the program closed it
  EXPECT_EQ(
      reg.open_engine("asyncio:8", "nmdcs", "203.0.113.50", "", nmdc_client(), {}, 3.0, "t3", why),
      "");
  EXPECT_EQ(why.code, "forbidden");
  EXPECT_TRUE(reg.links_of(id).empty());
  ASSERT_TRUE(reg.ban(id, false));
  EXPECT_EQ(
      reg.open_engine("asyncio:9", "nmdcs", "203.0.113.50", "", nmdc_client(), {}, 4.0, "t4", why),
      id);
}

// What a client says it is (ID5a): cleaned, kept per connection, updated as its protocol changes
// it, and the record's is its newest open connection's. A native client that says nothing is
// "unknown". The admin's views and whoami show it.
TEST(ClientRegistry, AClientsKindAndCapabilitiesAreKept) {
  reg_t::client_info raw;
  raw.kind = "Nicotina!";
  raw.version = std::string("4.0.9\x01") + std::string(100, 'v');
  raw.capabilities = {"chat", "chat", "Files.Share", "files.share", "", "conference.audio"};
  const reg_t::client_info c = reg_t::clean_client(raw);
  EXPECT_EQ(c.kind, "unknown") << "not a short lowercase name";
  EXPECT_EQ(c.version.size(), 64u);
  EXPECT_EQ(c.version.substr(0, 5), "4.0.9") << "control bytes dropped";
  EXPECT_EQ(c.capabilities, (std::vector<std::string>{"chat", "files.share", "conference.audio"}));
  raw.kind = "arigl-web";
  EXPECT_EQ(reg_t::clean_client(raw).kind, "arigl-web");

  reg_t reg(opts());
  reg.update({link(1, "bob")}, 1.0, "t1");
  const std::string bob = reg.identity_key("bob");
  EXPECT_EQ(reg.find(bob)->client.kind, "unknown") << "a Hello that says nothing";
  EXPECT_EQ(str_field(reg.whoami("bob"), "kind"), "unknown");

  // An NMDC client describes itself once its $MyINFO comes, and again when it changes (a share
  // that went to 0 drops files.share); the record follows its newest open connection.
  reg_t::refusal why;
  reg_t::client_info bare;
  bare.kind = "nmdc";
  const std::string id =
      reg.open_engine("nmdc:5", "nmdc", "198.51.100.20", "", bare, {}, 2.0, "t2", why);
  ASSERT_FALSE(id.empty());
  EXPECT_TRUE(reg.find(id)->client.capabilities.empty());
  reg_t::client_info sharing = nmdc_client("<ApexDC++ V:1.6>");
  sharing.capabilities.push_back("files.share");
  ASSERT_TRUE(reg.update_engine("nmdc:5", sharing));
  EXPECT_FALSE(reg.update_engine("nmdc:6", sharing));
  EXPECT_EQ(reg.find(id)->client.version, "<ApexDC++ V:1.6>");
  EXPECT_EQ(reg.find(id)->client.capabilities.back(), "files.share");
  ASSERT_TRUE(reg.update_engine("nmdc:5", nmdc_client("<ApexDC++ V:1.6>")));
  EXPECT_EQ(reg.find(id)->client.capabilities.back(), "files.transfer") << "share went to 0";

  const se::value_t list = reg.list_value();
  const se::list_ptr *l = std::get_if<se::list_ptr>(&list.v);
  ASSERT_TRUE(l && *l && (*l)->size() == 2u);
  bool saw_nmdc = false;
  for (const se::value_t &row : **l)
    if (str_field(row, "client_id") == id) {
      saw_nmdc = true;
      EXPECT_EQ(str_field(row, "kind"), "nmdc");
      EXPECT_EQ(str_list(row, "capabilities"),
                (std::vector<std::string>{"chat", "chat.dm", "files.search", "files.transfer"}));
    }
  EXPECT_TRUE(saw_nmdc);
  const se::value_t one = reg.record_value(id);
  EXPECT_EQ(str_field(one, "kind"), "nmdc");
}

// Where each native connection is (ID4c): update() queues a new one once, by its record and its
// log entry, for arisrvx's @host.geolocate, whose answer lands in that entry. A program's
// connection brings its own, so it isn't queued.
TEST(ClientRegistry, NewConnectionsAreLocatedOnce) {
  cvc::app app;
  reg_t reg(opts());
  reg_t::refusal why;
  reg.update({link(1, "bob")}, 1.0, "t1");
  const std::vector<reg_t::to_locate> asked = reg.take_to_locate();
  ASSERT_EQ(asked.size(), 1u);
  const std::string bob = reg.identity_key("bob");
  EXPECT_EQ(asked[0].client_id, bob);
  EXPECT_EQ(asked[0].address, "203.0.113.7") << "without the scheme and port";
  reg.update({link(1, "bob")}, 2.0, "t2");
  EXPECT_TRUE(reg.take_to_locate().empty()) << "once a connection";
  ASSERT_FALSE(
      reg.open_engine("nmdc:1", "nmdc", "198.51.100.9", "", {}, {}, 2.0, "t2", why).empty());
  EXPECT_TRUE(reg.take_to_locate().empty()) << "a program's connection brings its own";

  reg_t::geo_info geo;
  geo.country = "US";
  geo.city = std::string("Austin\x01");
  ASSERT_TRUE(reg.set_geo(bob, asked[0].seq, geo));
  EXPECT_EQ(reg.find(bob)->connections[0].geo.city, "Austin") << "control bytes dropped";
  EXPECT_FALSE(reg.set_geo(bob, asked[0].seq + 100, geo)) << "no such entry";
  EXPECT_FALSE(reg.set_geo("cnobody", 0, geo));
  reg.write(app, {});
  EXPECT_EQ(value_at(app, std::string(reg_t::kRoot) + "." + bob + ".connections.n" +
                              std::to_string(asked[0].seq) + ".geo.country"),
            "US");

  // A relay that takes none keeps only the newest.
  for (std::uint64_t i = 0; i < reg_t::kLocateMax + 10; ++i)
    reg.update({link(100 + i, "p" + std::to_string(i), "dev-" + std::to_string(i))}, 3.0, "t3");
  EXPECT_EQ(reg.take_to_locate().size(), reg_t::kLocateMax);
}

TEST(ClientRegistry, AnAdminRenamesWithoutTheRateLimit) {
  reg_t reg(opts());
  reg.update({link(1, "a", "dev-a"), link(2, "b", "dev-b")}, 1.0, "t");
  const std::string a = reg.identity_key("a");
  reg_t::refusal why;
  for (int i = 0; i < 6; ++i)
    ASSERT_TRUE(reg.rename(a, "n" + std::to_string(i), why)) << why.message;
  ASSERT_TRUE(reg.set_username("b", "taken", 1.0, why));
  EXPECT_FALSE(reg.rename(a, "TAKEN", why));
  EXPECT_EQ(why.code, "invalid");
  EXPECT_FALSE(reg.rename(a, "", why));
  EXPECT_FALSE(reg.rename("cnobody", "x", why));
}

TEST(ClientRegistry, LimitsAreCheckedAndCleared) {
  reg_t reg(opts());
  reg.update({link(1, "a")}, 1.0, "t");
  const std::string id = reg.identity_key("a");
  reg_t::refusal why;
  EXPECT_FALSE(reg.limits("a").has_value()) << "none set";
  EXPECT_TRUE(reg.set_limit(id, "memory_mb", se::value_t(std::int64_t(64)), why));
  EXPECT_TRUE(reg.set_limit(id, "time", se::value_t(2.5), why));
  EXPECT_TRUE(reg.set_limit(id, "guests", se::value_t(true), why));
  EXPECT_TRUE(reg.set_limit(id, "programs", se::value_t(false), why));
  EXPECT_FALSE(reg.set_limit(id, "guests", se::value_t(std::int64_t(1)), why)) << "a boolean";
  EXPECT_FALSE(reg.set_limit(id, "steps", se::value_t(std::int64_t(-1)), why)) << "not below 0";
  EXPECT_FALSE(reg.set_limit(id, "steps", se::value_t(2.5), why)) << "a whole number";
  EXPECT_FALSE(reg.set_limit(id, "steps", se::value_t(std::string("9")), why)) << "a number";
  EXPECT_FALSE(reg.set_limit(id, "concurrency", se::value_t(std::int64_t(2)), why));
  EXPECT_FALSE(reg.set_limit(id, "colour", se::value_t(true), why));
  EXPECT_EQ(why.code, "invalid");
  EXPECT_FALSE(reg.set_limit("cnobody", "steps", se::value_t(std::int64_t(1)), why));
  const std::optional<reg_t::client_limits> lim = reg.limits("a");
  ASSERT_TRUE(lim.has_value());
  EXPECT_EQ(lim->memory_mb, 64u);
  EXPECT_DOUBLE_EQ(lim->time, 2.5);
  EXPECT_EQ(lim->guests, std::optional<bool>(true));
  EXPECT_EQ(lim->programs, std::optional<bool>(false));
  EXPECT_EQ(lim->steps, 0u) << "unset: the document's";
  // Nil takes one back to the document's.
  EXPECT_TRUE(reg.set_limit(id, "memory_mb", se::value_t(), why));
  EXPECT_TRUE(reg.set_limit(id, "programs", se::value_t(), why));
  EXPECT_EQ(reg.limits("a")->memory_mb, 0u);
  EXPECT_FALSE(reg.limits("a")->programs.has_value());
  EXPECT_FALSE(reg.limits("nobody").has_value());

  cvc::app app;
  reg.write(app, {});
  const std::string base = std::string(reg_t::kRoot) + "." + id;
  EXPECT_EQ(value_at(app, base + ".limits.time"), "2.5");
  EXPECT_EQ(value_at(app, base + ".limits.guests"), "true");
  EXPECT_EQ(value_at(app, base + ".limits.memory_mb"), "<absent>");
}

TEST(ClientRegistry, TheAdminsViewsListActiveClientsFirst) {
  reg_t reg(opts());
  reg.update({link(1, "a", "dev-a")}, 1.0, "t1");
  reg.update({}, 2.0, "t2");
  reg.update({link(2, "b", "dev-b")}, 3.0, "t3");
  ASSERT_TRUE(reg.set_admin("b", true));
  const se::value_t all = reg.list_value();
  const se::list_ptr *l = std::get_if<se::list_ptr>(&all.v);
  ASSERT_TRUE(l && *l);
  ASSERT_EQ((*l)->size(), 2u);
  EXPECT_EQ(str_field((**l)[0], "client_id"), reg.identity_key("b"));
  EXPECT_EQ(str_field((**l)[0], "active"), "true");
  EXPECT_EQ(str_field((**l)[0], "admin"), "true");
  EXPECT_EQ(str_field((**l)[1], "active"), "false");

  const se::value_t rec = reg.record_value(reg.identity_key("b"));
  EXPECT_EQ(str_field(rec, "username"), reg.record_of("b")->username);
  const se::value_t *conns = se::field(rec, "connections");
  ASSERT_NE(conns, nullptr);
  const se::list_ptr *cl = std::get_if<se::list_ptr>(&conns->v);
  ASSERT_TRUE(cl && *cl);
  ASSERT_EQ((*cl)->size(), 1u);
  EXPECT_EQ(str_field((**cl)[0], "pid"), "b");
  EXPECT_EQ(str_field((**cl)[0], "public"), "203.0.113.7");
  EXPECT_NE(se::field(rec, "limits"), nullptr);
  EXPECT_TRUE(std::holds_alternative<std::monostate>(reg.record_value("cnobody").v));
}

TEST(RconGuard, ThreeWrongTriesLockOutAndTheLockDoubles) {
  conf::rcon_guard g;
  EXPECT_EQ(g.wait("1.2.3.4", "ca", 0.0), 0.0);
  g.failed("1.2.3.4", "ca", 1.0);
  g.failed("1.2.3.4", "ca", 2.0);
  EXPECT_EQ(g.wait("1.2.3.4", "ca", 2.0), 0.0) << "two are free";
  g.failed("1.2.3.4", "ca", 3.0);
  EXPECT_DOUBLE_EQ(g.wait("1.2.3.4", "ca", 3.0), 30.0);
  // Locked by address for another client, and by client from another address.
  EXPECT_GT(g.wait("1.2.3.4", "cb", 4.0), 0.0);
  EXPECT_GT(g.wait("5.6.7.8", "ca", 4.0), 0.0);
  EXPECT_EQ(g.wait("5.6.7.8", "cb", 4.0), 0.0);
  EXPECT_EQ(g.wait("1.2.3.4", "ca", 33.0), 0.0) << "the lock ends";
  g.failed("1.2.3.4", "ca", 34.0);
  EXPECT_DOUBLE_EQ(g.wait("1.2.3.4", "ca", 34.0), 60.0) << "then twice as long";
  // A right password clears both.
  g.succeeded("1.2.3.4", "ca");
  EXPECT_EQ(g.wait("1.2.3.4", "ca", 35.0), 0.0);
}

TEST(RconGuard, AnIpv6AddressCountsAsItsSlash64) {
  conf::rcon_guard g;
  // A new address in the /64 for each try, and a new client each time: still one address.
  g.failed("2001:db8:1:2::1", "c1", 1.0);
  g.failed("2001:db8:1:2::2", "c2", 2.0);
  g.failed("2001:db8:1:2:ffff::3", "c3", 3.0);
  EXPECT_DOUBLE_EQ(g.wait("2001:db8:1:2::4", "c4", 3.0), 30.0);
  EXPECT_EQ(g.wait("2001:db8:1:3::1", "c4", 3.0), 0.0) << "another /64 is another address";
  g.succeeded("2001:db8:1:2::9", "c4");
  EXPECT_EQ(g.wait("2001:db8:1:2::1", "c5", 4.0), 0.0) << "a right password clears the /64";
  // IPv4 stays per address, and a mapped address is its IPv4 address.
  g.failed("1.2.3.4", "d1", 5.0);
  g.failed("::ffff:1.2.3.4", "d2", 6.0);
  g.failed("1.2.3.4", "d3", 7.0);
  EXPECT_GT(g.wait("1.2.3.4", "d4", 7.0), 0.0);
  EXPECT_EQ(g.wait("1.2.3.5", "d4", 7.0), 0.0);
}

// A rename's name is in the room at once, before the client's presence.joined has arrived, so a
// chat post it sends right after asking carries it (arisrvx_bridge_arigl_*).
TEST(ClientRegistry, ARenamesNameIsWrittenAtOnce) {
  cvc::app app;
  reg_t reg(opts());
  reg.update({link(1, "bob")}, 1.0, "t1");
  reg_t::refusal why;
  ASSERT_TRUE(reg.set_username("bob", "Bob", 1.0, why));
  const std::string name = conf::room_participant_path("r", "bob") + ".profile.name";
  EXPECT_EQ(value_at(app, name), "<absent>");
  reg.write_name(app, "bob"); // not present yet
  EXPECT_EQ(value_at(app, name), "Bob");
  reg.write_name(app, "nobody"); // no record: nothing
  EXPECT_EQ(value_at(app, conf::room_participant_path("r", "nobody") + ".profile.name"),
            "<absent>");
}

// Ids and names across a restart (ARISRV_IDENTITY.md 2.10, D9): what saved() holds, and what a
// registry under the same salt makes of it.
TEST(ClientRegistry, ARestartUnderTheSameSaltKeepsIdsNamesAndBans) {
  std::string text, bob_id, eve_id;
  {
    reg_t reg(opts());
    reg_t::refusal why;
    reg.update({link(1, "bob"), link(2, "eve", "dev-e")}, 1.0, "2026-12-20T10:00:00Z");
    ASSERT_TRUE(reg.set_username("bob", "Bob", 1.0, why)) << why.message;
    bob_id = reg.identity_key("bob");
    eve_id = reg.identity_key("eve");
    ASSERT_TRUE(reg.ban(eve_id, true));
    reg.update({link(1, "bob"), link(2, "eve", "dev-e")}, 1.5, "2026-12-20T10:04:00Z");
    reg.update({}, 2.0, "2026-12-20T10:05:00Z"); // last seen: the last pass they were there
    text = reg.saved();
  }
  EXPECT_EQ(text.rfind(std::string(reg_t::kSavedHeader) + "\n", 0), 0u);
  EXPECT_NE(text.find(bob_id + "\t2026-12-20T10:00:00Z\t2026-12-20T10:04:00Z\t0\tBob\n"),
            std::string::npos);
  EXPECT_EQ(text.find("203.0.113.7"), std::string::npos); // no addresses on disk

  reg_t again(opts());
  EXPECT_EQ(again.restore(text), 2u);
  const reg_t::record *saved = again.find(bob_id);
  ASSERT_NE(saved, nullptr);
  EXPECT_FALSE(saved->active);
  EXPECT_EQ(saved->username, "Bob");
  // The same device, under a new pid as every launch is: its id, name and first seen are back.
  again.update({link(7, "bob-relaunched")}, 1.0, "2026-12-20T11:00:00Z");
  EXPECT_EQ(again.identity_key("bob-relaunched"), bob_id);
  const reg_t::record *rec = again.record_of("bob-relaunched");
  ASSERT_NE(rec, nullptr);
  EXPECT_EQ(rec->username, "Bob");
  EXPECT_EQ(rec->first_seen, "2026-12-20T10:00:00Z");
  // And the ban: the relay is told to close it.
  again.update({link(7, "bob-relaunched"), link(8, "eve2", "dev-e")}, 2.0, "2026-12-20T11:00:01Z");
  const std::vector<reg_t::link_ref> kick = again.take_banned_links();
  ASSERT_EQ(kick.size(), 1u);
  EXPECT_EQ(kick[0].connection, 8u);
}

TEST(ClientRegistry, UnderAnotherSaltNoSavedIdMatches) {
  reg_t reg(opts());
  reg_t::refusal why;
  reg.update({link(1, "bob")}, 1.0, "t1");
  ASSERT_TRUE(reg.set_username("bob", "Bob", 1.0, why));
  reg_t::options other = opts();
  other.salt = "another-salt";
  reg_t again(other);
  EXPECT_EQ(again.restore(reg.saved()), 1u);
  again.update({link(2, "bob")}, 1.0, "t2");
  EXPECT_NE(again.identity_key("bob"), reg.identity_key("bob"));
  EXPECT_NE(again.record_of("bob")->username, "Bob");
}

TEST(ClientRegistry, RestoreSkipsWhatIsNotARecordAndKeepsTheLatestUnderTheCap) {
  const std::string a = "c" + std::string(31, 'a'), b = "c" + std::string(31, 'b'),
                    c = "c" + std::string(31, 'c'), d = "c" + std::string(31, 'd');
  const std::string text = std::string(reg_t::kSavedHeader) + "\n" + a +
                           "\t2026-01-01T00:00:00Z\t2026-01-01T00:00:00Z\t0\tann\n" +
                           "cXYZ\t2026-01-02T00:00:00Z\t2026-01-02T00:00:00Z\t0\tbad-id\n" + b +
                           "\t2026-01-02T00:00:00Z\t2026-01-03T00:00:00Z\t1\tbea\r\n" + c +
                           "\t2026-01-02T00:00:00Z\t2026-01-04T00:00:00Z\t0\t ca \n" + d +
                           "\t2026-01-02T00:00:00Z\t2026-01-05T00:00:00Z\t2\tdee\n" + a +
                           "\t2026-01-01T00:00:00Z\t2026-01-09T00:00:00Z\t0\tann-again\n" + c +
                           "\t2026-01-02T00:00:00Z\t2026-01-04T00:00:00Z\t0\tcat\n" +
                           "too\tfew\tfields\n";
  EXPECT_EQ(reg_t(opts()).restore("cvc-clients/0\n" + text.substr(text.find('\n') + 1)), 0u);
  // Valid: a (its first line; a repeat is skipped), b, c (its second line: " ca " is not clean).
  // The cap of 2 leaves out the one seen longest ago, a.
  reg_t reg(opts(2));
  EXPECT_EQ(reg.restore(text), 2u);
  EXPECT_EQ(reg.find(a), nullptr);
  ASSERT_NE(reg.find(b), nullptr);
  EXPECT_TRUE(reg.find(b)->banned);
  ASSERT_NE(reg.find(c), nullptr);
  EXPECT_EQ(reg.find(c)->username, "cat");
  // A new client at the cap evicts the restored one gone longest, b, before c.
  reg.update({link(1, "new")}, 1.0, "t1");
  EXPECT_EQ(reg.find(b), nullptr);
  EXPECT_NE(reg.find(c), nullptr);
}

TEST(ClientRegistry, SavedChangesMoveWithWhatTheFileHolds) {
  reg_t reg(opts());
  std::uint64_t at = reg.saved_changes();
  reg.update({link(1, "bob")}, 1.0, "t1");
  EXPECT_GT(reg.saved_changes(), at); // a new client
  at = reg.saved_changes();
  reg.update({link(1, "bob")}, 2.0, "t2");
  EXPECT_EQ(reg.saved_changes(), at); // only its last seen moved
  reg_t::refusal why;
  ASSERT_TRUE(reg.set_username("bob", "Bob", 2.0, why));
  EXPECT_GT(reg.saved_changes(), at);
  at = reg.saved_changes();
  reg.update({}, 3.0, "t3");
  EXPECT_GT(reg.saved_changes(), at); // it left
}

TEST(ClientRegistry, TheSaltFileIsMadeOnceAndKept) {
  namespace fs = std::filesystem;
  const fs::path dir =
      fs::temp_directory_path() / ("cvc-salt-test-" + std::to_string(std::random_device{}()));
  const std::string path = (dir / "sub" / "salt").string();
  std::string salt, again, why;
  ASSERT_TRUE(reg_t::salt_file(path, salt, why)) << why;
  EXPECT_EQ(salt.size(), 64u);
  ASSERT_TRUE(reg_t::salt_file(path, again, why)) << why;
  EXPECT_EQ(again, salt);
  ASSERT_TRUE(reg_t::write_file(path, "not hex\n"));
  EXPECT_FALSE(reg_t::salt_file(path, again, why));
  EXPECT_NE(why.find("no salt"), std::string::npos);
  // write_file replaces a file that is there.
  ASSERT_TRUE(reg_t::write_file(path, std::string(40, 'a') + "\n"));
  ASSERT_TRUE(reg_t::salt_file(path, again, why)) << why;
  EXPECT_EQ(again, std::string(40, 'a'));
  std::error_code ec;
  fs::remove_all(dir, ec);
}

// A relay byte stream's end-to-end encryption (cvc/state/relay_stream_e2ee.h; RELAY_STREAMS.md
// §2.2, X9): the signed handshake, the secretstream, and what a relay that lies cannot do. Built
// natively and, for the browser, as plain wasm under node (ci.yml's wasm-guests job), where it must
// run rather than skip: libsodium and OpenSSL are in every build.

#include <cstdlib>
#include <cvc/state/relay_stream_e2ee.h>
#include <cvc/state/state_device_key.h>
#include <gtest/gtest.h>
#include <memory>
#include <string>

namespace {

using cvc::x9_session;

// A device's key for one relay, from a fixed seed.
std::shared_ptr<const cvc::state_device_signer> device(char fill) {
  return cvc::state_device_signer::derive(std::string(32, fill), "ws://relay.test:7700");
}

const std::string kStream(16, '\x5a');

struct pair_of_ends {
  std::shared_ptr<const cvc::state_device_signer> alice = device('a'), bob = device('b');
  std::unique_ptr<x9_session> opener, receiver;
  pair_of_ends() {
    opener = x9_session::start(*alice, kStream, /*opener=*/true, "alice", "bob");
    receiver = x9_session::start(*bob, kStream, /*opener=*/false, "bob", "alice");
  }
};

// A build configured with libsodium and OpenSSL runs these with CVC_REQUIRE_E2EE set (the tests'
// CMakeLists, and the wasm lane's check): there they must run, never skip.
#define REQUIRE_E2EE()                                                                             \
  if (!cvc::relay_stream_e2ee_available()) {                                                       \
    if (std::getenv("CVC_REQUIRE_E2EE"))                                                           \
      FAIL() << "built with libsodium and OpenSSL, yet end-to-end encryption is unavailable";      \
    GTEST_SKIP() << "built without libsodium or device keys (OpenSSL)";                            \
  }

} // namespace

TEST(RelayStreamE2ee, TwoEndsAgreeAndTheStreamOpensInOrder) {
  REQUIRE_E2EE();
  pair_of_ends p;
  ASSERT_TRUE(p.alice && p.bob);
  ASSERT_TRUE(p.opener && p.receiver);
  EXPECT_EQ(p.opener->hello().size(), cvc::kX9HelloBytes);
  EXPECT_EQ(p.opener->hello().substr(1, 32), p.alice->public_key()) << "it names its device key";
  EXPECT_FALSE(p.opener->ready());
  // Each checks the other's hello against the key the relay published for it.
  EXPECT_EQ(p.receiver->finish(p.opener->hello(), p.alice->public_key()), "");
  EXPECT_EQ(p.opener->finish(p.receiver->hello(), p.bob->public_key()), "");
  ASSERT_TRUE(p.opener->ready() && p.receiver->ready());
  EXPECT_NE(p.opener->finish(p.receiver->hello(), p.bob->public_key()), "") << "once";

  const std::string header = p.opener->header();
  ASSERT_EQ(header.size(), cvc::kX9HeaderBytes);
  EXPECT_EQ(p.opener->header(), "") << "one header a stream";
  const std::string m1 = p.opener->seal("the meta", false);
  const std::string m2 = p.opener->seal(std::string(1000, 'x'), false);
  const std::string last = p.opener->seal("", true);
  EXPECT_EQ(m1.size(), 8 + cvc::kX9ChunkOverhead);
  EXPECT_EQ(last.size(), cvc::kX9ChunkOverhead);
  EXPECT_EQ(m1.find("the meta"), std::string::npos) << "the relay sees no plaintext";

  ASSERT_TRUE(p.receiver->take_header(header));
  std::string plain;
  bool final = true;
  ASSERT_TRUE(p.receiver->open(m1, plain, final));
  EXPECT_EQ(plain, "the meta");
  EXPECT_FALSE(final);
  ASSERT_TRUE(p.receiver->open(m2, plain, final));
  EXPECT_EQ(plain, std::string(1000, 'x'));
  ASSERT_TRUE(p.receiver->open(last, plain, final));
  EXPECT_EQ(plain, "");
  EXPECT_TRUE(final) << "the opener's last message says so";

  // Both ends show one fingerprint, in either order.
  const std::string fp = cvc::x9_fingerprint(p.alice->public_key(), p.bob->public_key());
  EXPECT_EQ(fp.size(), 47u) << "40 hex digits in 8 groups";
  EXPECT_EQ(fp, cvc::x9_fingerprint(p.bob->public_key(), p.alice->public_key()));
  EXPECT_EQ(cvc::x9_fingerprint(p.opener->device_key(), p.opener->peer_key()),
            cvc::x9_fingerprint(p.receiver->device_key(), p.receiver->peer_key()));
}

TEST(RelayStreamE2ee, ARelayThatSwapsADeviceKeyIsCaught) {
  REQUIRE_E2EE();
  pair_of_ends p;
  const auto mallory = device('m');
  ASSERT_TRUE(mallory);

  // The relay publishes its own key for alice: her real hello names another key.
  std::string why = p.receiver->finish(p.opener->hello(), mallory->public_key());
  EXPECT_NE(why.find("not the one the relay published"), std::string::npos) << why;
  EXPECT_FALSE(p.receiver->ready());

  // It answers in alice's place with a hello of its own, naming alice's published key: the
  // signature is not hers.
  auto forged = x9_session::start(*mallory, kStream, true, "alice", "bob");
  std::string hello = forged->hello();
  hello.replace(1, 32, p.alice->public_key());
  why = p.receiver->finish(hello, p.alice->public_key());
  EXPECT_NE(why.find("not signed by its device key"), std::string::npos) << why;

  // A hello from another stream, or for the other role, does not pass either.
  auto other = x9_session::start(*p.alice, std::string(16, '\x01'), true, "alice", "bob");
  why = p.receiver->finish(other->hello(), p.alice->public_key());
  EXPECT_NE(why.find("not signed"), std::string::npos) << why;
  auto as_receiver = x9_session::start(*p.alice, kStream, false, "alice", "bob");
  why = p.receiver->finish(as_receiver->hello(), p.alice->public_key());
  EXPECT_NE(why.find("not signed"), std::string::npos) << why;
  EXPECT_NE(p.receiver->finish(std::string(10, 'h'), p.alice->public_key()), "");

  // The limit (RELAY_STREAMS.md §2.3): a relay that publishes its own key for each end and sits in
  // the middle completes both handshakes, but each end then shows a different fingerprint.
  const std::string at_bob = cvc::x9_fingerprint(mallory->public_key(), p.bob->public_key());
  const std::string at_alice = cvc::x9_fingerprint(p.alice->public_key(), mallory->public_key());
  EXPECT_NE(at_bob, at_alice);
  EXPECT_NE(at_bob, cvc::x9_fingerprint(p.alice->public_key(), p.bob->public_key()));
}

TEST(RelayStreamE2ee, AnAlteredDroppedOrReorderedChunkFailsAndNothingAfterIt) {
  REQUIRE_E2EE();
  pair_of_ends p;
  ASSERT_EQ(p.receiver->finish(p.opener->hello(), p.alice->public_key()), "");
  ASSERT_EQ(p.opener->finish(p.receiver->hello(), p.bob->public_key()), "");
  const std::string header = p.opener->header();
  const std::string m1 = p.opener->seal("one", false);
  std::string plain;
  bool final = false;

  {
    // Another receiver's session (a relay that answered alice itself, say) reads nothing of it.
    auto r = x9_session::start(*p.bob, kStream, false, "bob", "alice");
    ASSERT_EQ(r->finish(p.opener->hello(), p.alice->public_key()), "");
    // r's keys come from a new ephemeral key, so it cannot read p.opener's stream at all.
    ASSERT_TRUE(r->take_header(header));
    EXPECT_FALSE(r->open(m1, plain, final)) << "another session's keys";
  }
  // Altered: one bit.
  ASSERT_TRUE(p.receiver->take_header(header));
  std::string bad = m1;
  bad[3] ^= 1;
  EXPECT_FALSE(p.receiver->open(bad, plain, final));
  EXPECT_FALSE(p.receiver->open(m1, plain, final)) << "after a bad message nothing opens";

  // Dropped (or reordered): the next message is not the one expected.
  pair_of_ends q;
  ASSERT_EQ(q.receiver->finish(q.opener->hello(), q.alice->public_key()), "");
  ASSERT_EQ(q.opener->finish(q.receiver->hello(), q.bob->public_key()), "");
  ASSERT_TRUE(q.receiver->take_header(q.opener->header()));
  const std::string a = q.opener->seal("a", false);
  const std::string b = q.opener->seal("b", false);
  (void)a; // dropped on the way
  EXPECT_FALSE(q.receiver->open(b, plain, final));
}

TEST(RelayStreamE2ee, BothEndsSignTheTagSoARelayCannotChangeIt) {
  REQUIRE_E2EE();
  const auto alice = device('a'), bob = device('b');
  auto opener = x9_session::start(*alice, kStream, true, "alice", "bob", "offer-1");
  // The relay hands bob the open with another tag: he checks alice's hello over the one he has.
  auto fooled = x9_session::start(*bob, kStream, false, "bob", "alice", "offer-2");
  const std::string why = fooled->finish(opener->hello(), alice->public_key());
  EXPECT_NE(why.find("not signed"), std::string::npos) << why;
  auto told = x9_session::start(*bob, kStream, false, "bob", "alice", "offer-1");
  EXPECT_EQ(told->finish(opener->hello(), alice->public_key()), "");
  EXPECT_EQ(opener->finish(told->hello(), bob->public_key()), "");
  // And alice checks bob's answer over the tag she sent.
  auto other = x9_session::start(*alice, kStream, true, "alice", "bob", "offer-1");
  EXPECT_NE(other->finish(fooled->hello(), bob->public_key()), "");
}

TEST(RelayStreamE2ee, AnEndedStreamKeepsNoSecret) {
  REQUIRE_E2EE();
  pair_of_ends p;
  ASSERT_EQ(p.receiver->finish(p.opener->hello(), p.alice->public_key()), "");
  ASSERT_EQ(p.opener->finish(p.receiver->hello(), p.bob->public_key()), "");
  ASSERT_TRUE(p.receiver->take_header(p.opener->header()));
  const std::string m1 = p.opener->seal("one", false);
  p.opener->wipe();
  p.receiver->wipe();
  EXPECT_EQ(p.opener->seal("two", false), "") << "nothing seals after";
  std::string plain;
  bool final = false;
  EXPECT_FALSE(p.receiver->open(m1, plain, final)) << "nothing opens after";
  EXPECT_EQ(cvc::x9_fingerprint(p.opener->device_key(), p.opener->peer_key()),
            cvc::x9_fingerprint(p.alice->public_key(), p.bob->public_key()))
      << "the device keys stay, for the fingerprint";

  // Wiped before its stream began: it starts none, with the key it no longer has.
  pair_of_ends q;
  ASSERT_EQ(q.receiver->finish(q.opener->hello(), q.alice->public_key()), "");
  ASSERT_EQ(q.opener->finish(q.receiver->hello(), q.bob->public_key()), "");
  const std::string header = q.opener->header();
  q.opener->wipe();
  q.receiver->wipe();
  EXPECT_EQ(q.opener->header(), "");
  EXPECT_EQ(q.opener->seal("x", false), "");
  EXPECT_FALSE(q.receiver->take_header(header));
  pair_of_ends r;
  ASSERT_EQ(r.receiver->finish(r.opener->hello(), r.alice->public_key()), "");
  ASSERT_EQ(r.opener->finish(r.receiver->hello(), r.bob->public_key()), "");
  r.opener->wipe();
  EXPECT_EQ(r.opener->header(), "") << "no header from a wiped session";
}

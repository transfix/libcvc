/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// Call tokens (cvc/net/call_token.h, docs/roadmap/ARIADNE_CALLS.md §2.1): the interop vector TX.WTF
// signs too (cy-pca/txwtf CALLS_AND_GUESTS.md, C1e), so the two agree byte for byte, and a refusal
// for each bad part. The vector is long expired: every check takes its clock.

#include <climits>
#include <cvc/net/call_token.h>
#include <cvc/net/oidc.h>
#include <cvc/state/state_device_key.h>
#include <gtest/gtest.h>
#include <string>

namespace {

namespace cn = cvc::net;

// Test-only keys. TX.WTF's signing seed is the bytes 0x01 to 0x20, and the member's device seed the
// bytes 0x21 to 0x40; these are their Ed25519 public keys.
const char *kKeys = R"({"keys":[{"kty":"OKP","crv":"Ed25519",)"
                    R"("x":"ebVWLo_mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ",)"
                    R"("kid":"calls-test-1","alg":"EdDSA","use":"sig"}]})";
const char *kToken =
    "eyJhbGciOiJFZERTQSIsImtpZCI6ImNhbGxzLXRlc3QtMSIsInR5cCI6ImN2Yy1jYWxsK2p3dCJ9."
    "eyJpc3MiOiJodHRwczovL3R4d3RmLnRlc3QiLCJhdWQiOiJ3c3M6Ly90eHd0Zi50ZXN0L3JlbGF5IiwiY2FsbCI6ImM0bG"
    "xUM3N0VmVjdG9yMDAwMDAwQUEiLCJzdWIiOiI0MiIsIm5hbWUiOiJhZGEiLCJndWVzdCI6ZmFsc2UsImRrIjoiNV9GaW9R"
    "dnNWWnItb1pYazNPaExhVmFOWFN5d2xqNjBSc0JvWGlzWDh2QSIsIm1heCI6OCwibWVkaWEiOiJ2aWRlbyIsImlhdCI6MT"
    "c2NTIzODQwMCwiZXhwIjoxNzY1MjM4NTIwLCJqdGkiOiJBQUVDQXdRRkJnY0lDUW9MREEwT0R3In0."
    "wOyJWmWZKFCBUMxya5DW1Ve_ZDQYgZEsN2vcRtK1HQvY2jZMR3pQUKYjmeEovY-Q_NU2SzDuSSTHRTHBV4OwDA";
const char *kIssuer = "https://txwtf.test";
const char *kAudience = "wss://txwtf.test/relay";
constexpr std::int64_t kIat = 1765238400, kExp = 1765238520;
const char *kDk = "5_FioQvsVZr-oZXk3OhLaVaNXSywlj60RsBoXisX8vA";

cn::call_key_set vector_keys() {
  std::string why;
  const std::optional<cn::call_key_set> k = cn::parse_call_keys(kKeys, &why);
  EXPECT_TRUE(k) << why;
  return k ? *k : cn::call_key_set{};
}

cn::call_token_check check(const std::string &jwt, std::int64_t now = kIat + 60) {
  return cn::check_call_token(jwt, vector_keys(), kIssuer, kAudience, now);
}

// The token's three parts.
struct parts {
  std::string header, payload, signature;
};
parts split(const std::string &jwt) {
  const std::size_t a = jwt.find('.'), b = jwt.find('.', a + 1);
  return {jwt.substr(0, a), jwt.substr(a + 1, b - a - 1), jwt.substr(b + 1)};
}
std::string b64(const std::string &bytes) { return cn::oidc::base64url_encode(bytes); }
std::string unb64(const std::string &text) { return cn::oidc::base64url_decode(text).value_or(""); }

// A token for KEYS' key signed by SIGNER, with HEADER and PAYLOAD as given (JSON).
std::string mint(const cvc::state_device_signer &signer, const std::string &header,
                 const std::string &payload) {
  const std::string signing = b64(header) + "." + b64(payload);
  return signing + "." + b64(signer.sign(signing));
}

std::string claims(std::int64_t iat, std::int64_t exp, const std::string &extra = "",
                   const std::string &max = "8", const std::string &media = "\"audio\"") {
  return std::string(R"({"iss":"https://txwtf.test","aud":"wss://txwtf.test/relay",)") +
         R"("call":"room_1-x","sub":"guest:7","name":"Bo","guest":true,"dk":")" + kDk +
         R"(","max":)" + max + R"(,"media":)" + media + R"(,"iat":)" + std::to_string(iat) +
         R"(,"exp":)" + std::to_string(exp) + R"(,"jti":"j1")" + extra + "}";
}
const char *kHeader = R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"mint-1"})";

} // namespace

TEST(CallTokenTest, TheInteropVectorVerifiesWithItsClaims) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const cn::call_key_set keys = vector_keys();
  ASSERT_EQ(keys.keys.size(), 1u);
  EXPECT_EQ(keys.keys[0].kid, "calls-test-1");
  EXPECT_EQ(b64(keys.keys[0].key), "ebVWLo_mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ");

  const cn::call_token_check c = check(kToken);
  ASSERT_EQ(c.status, cn::call_token_status::ok) << c.why;
  EXPECT_EQ(c.claims.iss, kIssuer);
  EXPECT_EQ(c.claims.aud, kAudience);
  EXPECT_EQ(c.claims.call, "c4llT3stVector000000AA");
  EXPECT_EQ(c.claims.sub, "42");
  EXPECT_EQ(c.claims.name, "ada");
  EXPECT_FALSE(c.claims.guest);
  EXPECT_EQ(b64(c.claims.dk), kDk);
  EXPECT_EQ(c.claims.dk.size(), 32u);
  EXPECT_EQ(c.claims.max, 8);
  EXPECT_EQ(c.claims.media, "video");
  EXPECT_EQ(c.claims.iat, kIat);
  EXPECT_EQ(c.claims.exp, kExp);
  EXPECT_EQ(c.claims.jti, "AAECAwQFBgcICQoLDA0ODw");
}

TEST(CallTokenTest, ItsTimesHoldWithThirtySecondsOfSkew) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  EXPECT_EQ(check(kToken, kExp).status, cn::call_token_status::ok);
  EXPECT_EQ(check(kToken, kExp + 30).status, cn::call_token_status::ok) << "within the skew";
  const cn::call_token_check late = check(kToken, kExp + 31);
  EXPECT_EQ(late.status, cn::call_token_status::expired);
  EXPECT_STREQ(cn::call_token_status_name(late.status), "expired");
  EXPECT_EQ(late.claims.call, "c4llT3stVector000000AA") << "what the log names";
  EXPECT_EQ(late.claims.sub, "42");
  EXPECT_EQ(check(kToken, kIat - 30).status, cn::call_token_status::ok) << "within the skew";
  EXPECT_EQ(check(kToken, kIat - 31).status, cn::call_token_status::refused) << "iat ahead";
  EXPECT_EQ(check(kToken, 0).status, cn::call_token_status::refused);
}

// A member takes a peer's token (ARIADNE_CALLS.md §4.2) long after its admission, but not across
// days, and only for its own call; the signature, the issuer and the audience still hold.
TEST(CallTokenTest, AMemberTakesAPeersTokenWithinADayOfItsExp) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const auto member = [](const std::string &jwt, std::int64_t now,
                         const std::string &call = "c4llT3stVector000000AA") {
    return cn::check_call_token_member(jwt, vector_keys(), kIssuer, kAudience, call, now);
  };
  EXPECT_EQ(member(kToken, kIat + 60).status, cn::call_token_status::ok);
  const cn::call_token_check late = member(kToken, kExp + 23 * 3600);
  EXPECT_EQ(late.status, cn::call_token_status::ok) << late.why << ": 23 h past its exp";
  EXPECT_EQ(late.claims.sub, "42");
  EXPECT_EQ(late.claims.dk.size(), 32u);
  EXPECT_EQ(member(kToken, kExp + cn::kCallTokenMaxAgeS).status, cn::call_token_status::ok);
  const cn::call_token_check old = member(kToken, kExp + 25 * 3600);
  EXPECT_EQ(old.status, cn::call_token_status::refused) << "25 h past its exp";
  EXPECT_NE(old.why.find("24 h"), std::string::npos) << old.why;
  EXPECT_EQ(member(kToken, kIat - 3600).status, cn::call_token_status::ok)
      << "its iat is not checked against this member's clock";
  EXPECT_EQ(member(kToken, kIat + 60, "another_call").status, cn::call_token_status::refused);
  parts t = split(kToken);
  t.signature[3] = t.signature[3] == 'A' ? 'B' : 'A';
  EXPECT_EQ(member(t.header + "." + t.payload + "." + t.signature, kIat + 60).status,
            cn::call_token_status::refused)
      << "the signature still holds";
  EXPECT_EQ(cn::check_call_token_member(kToken, vector_keys(), kIssuer, "wss://elsewhere",
                                        "c4llT3stVector000000AA", kIat + 60)
                .status,
            cn::call_token_status::refused)
      << "and the audience";
}

TEST(CallTokenTest, AFlippedSignatureByteIsRefused) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const parts p = split(kToken);
  for (std::size_t at : {std::size_t{0}, std::size_t{31}, std::size_t{63}}) {
    std::string sig = unb64(p.signature);
    ASSERT_EQ(sig.size(), 64u);
    sig[at] = static_cast<char>(sig[at] ^ 0x01);
    const cn::call_token_check c = check(p.header + "." + p.payload + "." + b64(sig));
    EXPECT_EQ(c.status, cn::call_token_status::refused) << "byte " << at;
    EXPECT_NE(c.why.find("signature"), std::string::npos) << c.why;
  }
  EXPECT_EQ(check(p.header + "." + p.payload + "." + b64(unb64(p.signature).substr(0, 63))).status,
            cn::call_token_status::refused)
      << "a short signature";
}

TEST(CallTokenTest, AChangedClaimIsRefused) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const parts p = split(kToken);
  const std::string payload = unb64(p.payload);
  for (const auto &[from, to] :
       {std::pair<std::string, std::string>{"\"sub\":\"42\"", "\"sub\":\"43\""},
        {"\"media\":\"video\"", "\"media\":\"audio\""},
        {"\"guest\":false", "\"guest\":true "},
        {"\"max\":8", "\"max\":2"}}) {
    std::string changed = payload;
    const std::size_t at = changed.find(from);
    ASSERT_NE(at, std::string::npos) << from;
    changed.replace(at, from.size(), to);
    const cn::call_token_check c = check(p.header + "." + b64(changed) + "." + p.signature);
    EXPECT_EQ(c.status, cn::call_token_status::refused) << to;
    EXPECT_NE(c.why.find("signature"), std::string::npos) << c.why;
  }
}

TEST(CallTokenTest, AnUnknownKidIsRefused) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  // The same key under another kid: the token's kid is not in the set.
  std::string other = kKeys;
  other.replace(other.find("calls-test-1"), 12, "calls-test-2");
  const std::optional<cn::call_key_set> keys = cn::parse_call_keys(other);
  ASSERT_TRUE(keys);
  const cn::call_token_check c = cn::check_call_token(kToken, *keys, kIssuer, kAudience, kIat);
  EXPECT_EQ(c.status, cn::call_token_status::refused);
  EXPECT_NE(c.why.find("kid"), std::string::npos) << c.why;
  // And a header naming another kid, with the vector's key set.
  const parts p = split(kToken);
  std::string header = unb64(p.header);
  header.replace(header.find("calls-test-1"), 12, "calls-test-9");
  EXPECT_EQ(check(b64(header) + "." + p.payload + "." + p.signature).status,
            cn::call_token_status::refused);
  EXPECT_EQ(cn::check_call_token(kToken, cn::call_key_set{}, kIssuer, kAudience, kIat).status,
            cn::call_token_status::refused)
      << "no keys at all";
}

TEST(CallTokenTest, TheIssuerAndAudienceMustBeTheRelays) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const cn::call_key_set keys = vector_keys();
  EXPECT_EQ(cn::check_call_token(kToken, keys, "https://evil.test", kAudience, kIat).status,
            cn::call_token_status::refused);
  EXPECT_EQ(cn::check_call_token(kToken, keys, kIssuer, "wss://other/relay", kIat).status,
            cn::call_token_status::refused);
}

TEST(CallTokenTest, ItsFormIsChecked) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const parts p = split(kToken);
  for (const std::string &bad :
       {std::string(), std::string("a.b"), p.header + "." + p.payload,
        p.header + "." + p.payload + "." + p.signature + ".x", p.header + ".." + p.signature,
        p.header + "." + p.payload + "=." + p.signature,
        p.header + "." + p.payload + "." + p.signature + "+", std::string(4097, 'a')}) {
    EXPECT_EQ(check(bad).status, cn::call_token_status::refused) << bad.substr(0, 60);
  }
  // The signature's base64url in its one spelling: a last character with stray low bits is not.
  {
    std::string sig = p.signature;
    ASSERT_EQ(sig.size() % 4, 2u);
    sig.back() = sig.back() == 'A' ? 'B' : static_cast<char>(sig.back() + 1);
    EXPECT_EQ(check(p.header + "." + p.payload + "." + sig).status, cn::call_token_status::refused)
        << "the same bytes spelled another way";
  }
}

// The header, with tokens signed by a key of the test's own, so only the header is wrong: alg from
// the key, never from the token; typ; no crit; no member twice.
TEST(CallTokenTest, ItsHeaderIsChecked) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const auto signer = cvc::state_device_signer::derive(std::string(32, 't'), "txwtf.test");
  ASSERT_TRUE(signer);
  cn::call_key_set keys;
  keys.keys.push_back({"mint-1", signer->public_key()});
  const auto run = [&](const std::string &header) {
    return cn::check_call_token(mint(*signer, header, claims(1000, 1300)), keys, kIssuer, kAudience,
                                1000);
  };
  ASSERT_EQ(run(kHeader).status, cn::call_token_status::ok) << "the good header, for contrast";
  for (const std::string &header :
       {std::string(R"({"alg":"none","typ":"cvc-call+jwt","kid":"mint-1"})"),
        std::string(R"({"alg":"HS256","typ":"cvc-call+jwt","kid":"mint-1"})"),
        std::string(R"({"alg":"EdDSA","typ":"JWT","kid":"mint-1"})"),
        std::string(R"({"alg":"EdDSA","kid":"mint-1"})"),
        std::string(R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"mint-1","crit":["x"]})"),
        std::string(R"({"alg":"EdDSA","typ":"cvc-call+jwt","kid":"mint-2"})"),
        std::string(R"({"alg":"HS256","alg":"EdDSA","typ":"cvc-call+jwt","kid":"mint-1"})")}) {
    const cn::call_token_check c = run(header);
    EXPECT_EQ(c.status, cn::call_token_status::refused) << header;
    EXPECT_FALSE(c.verified) << header;
  }
}

// Tokens minted here, with a key of the test's own, for the claims' forms.
TEST(CallTokenTest, EachClaimsFormIsChecked) {
  if (!cvc::device_keys_available())
    GTEST_SKIP() << "no Ed25519 in this build";
  const auto signer = cvc::state_device_signer::derive(std::string(32, 't'), "txwtf.test");
  ASSERT_TRUE(signer);
  cn::call_key_set keys;
  keys.keys.push_back({"mint-1", signer->public_key()});
  const auto run = [&](const std::string &payload, std::int64_t now = 1000) {
    return cn::check_call_token(mint(*signer, kHeader, payload), keys, kIssuer, kAudience, now);
  };
  const cn::call_token_check good = run(claims(1000, 1300));
  ASSERT_EQ(good.status, cn::call_token_status::ok) << good.why;
  EXPECT_EQ(good.claims.call, "room_1-x");
  EXPECT_EQ(good.claims.sub, "guest:7");
  EXPECT_TRUE(good.claims.guest);
  EXPECT_EQ(good.claims.media, "audio");
  EXPECT_EQ(run(claims(1000, 1301)).status, cn::call_token_status::refused) << "a life over 300";
  EXPECT_EQ(run(claims(1000, 1000)).status, cn::call_token_status::refused) << "exp at iat";
  EXPECT_EQ(run(claims(1000, 1300), 1331).status, cn::call_token_status::expired);
  EXPECT_EQ(run(claims(1000, 1300, R"(,"nbf":1100)")).status, cn::call_token_status::refused)
      << "nbf ahead";
  EXPECT_EQ(run(claims(1000, 1300, "", "9")).status, cn::call_token_status::refused) << "max 9";
  EXPECT_EQ(run(claims(1000, 1300, "", "1")).status, cn::call_token_status::refused) << "max 1";
  EXPECT_EQ(run(claims(1000, 1300, "", "8", "\"screen\"")).status, cn::call_token_status::refused);
  const auto with = [&](const std::string &from, const std::string &to) {
    std::string p = claims(1000, 1300);
    p.replace(p.find(from), from.size(), to);
    return run(p).status;
  };
  EXPECT_EQ(with("\"room_1-x\"", "\"room.1\""), cn::call_token_status::refused) << "a dot";
  EXPECT_EQ(with("\"room_1-x\"", "\"" + std::string(65, 'c') + "\""),
            cn::call_token_status::refused);
  EXPECT_EQ(with("\"guest:7\"", "\"\""), cn::call_token_status::refused) << "no sub";
  EXPECT_EQ(with("\"Bo\"", "\"" + std::string(65, 'n') + "\""), cn::call_token_status::refused);
  EXPECT_EQ(with("\"Bo\"", "\"B\\u0007o\""), cn::call_token_status::refused) << "a control";
  EXPECT_EQ(with("\"guest\":true", "\"guest\":1"), cn::call_token_status::refused);
  EXPECT_EQ(with(kDk, "AAAA"), cn::call_token_status::refused) << "a short dk";
  EXPECT_EQ(with("\"jti\":\"j1\"", "\"jti\":\"\""), cn::call_token_status::refused);
  EXPECT_EQ(with("\"iat\":1000", "\"iat\":1000.5"), cn::call_token_status::refused);
  EXPECT_EQ(with("\"aud\":\"wss://txwtf.test/relay\"", "\"aud\":[\"wss://txwtf.test/relay\"]"),
            cn::call_token_status::refused)
      << "aud is a string";
  EXPECT_EQ(with("\"sub\":\"guest:7\"", "\"sub\":\"guest:8\",\"sub\":\"guest:7\""),
            cn::call_token_status::refused)
      << "a claim twice";
  EXPECT_EQ(run(claims(-100, 100), 0).status, cn::call_token_status::refused) << "iat before 0";
  const std::int64_t big = std::int64_t(1) << 40;
  EXPECT_EQ(run(claims(big - 10, big + 10), big).status, cn::call_token_status::refused)
      << "past 2^40";
  EXPECT_EQ(run(claims(1000, 1300), INT64_MAX).status, cn::call_token_status::expired)
      << "no overflow at the clock's end";
  EXPECT_EQ(run(claims(1000, 1300), INT64_MIN).status, cn::call_token_status::refused)
      << "nor at its start";
  EXPECT_EQ(with("\"Bo\"", "\"Zoë\""), cn::call_token_status::ok) << "UTF-8 names";
}

TEST(CallTokenTest, AKeySetIsReadStrictly) {
  std::string why;
  EXPECT_FALSE(cn::parse_call_keys("not json", &why));
  EXPECT_FALSE(cn::parse_call_keys(R"({"nokeys":[]})", &why));
  // A set with no Ed25519 key is one: every token is refused under it (a revoked key).
  const std::optional<cn::call_key_set> none = cn::parse_call_keys(R"({"keys":[]})", &why);
  ASSERT_TRUE(none) << why;
  EXPECT_TRUE(none->keys.empty());
  const std::optional<cn::call_key_set> rsa =
      cn::parse_call_keys(R"({"keys":[{"kty":"RSA","n":"x","e":"AQAB","kid":"r"}]})", &why);
  ASSERT_TRUE(rsa) << why;
  EXPECT_TRUE(rsa->keys.empty()) << "only an RSA key";
  EXPECT_FALSE(cn::parse_call_keys(R"({"keys":[],"keys":[]})", &why)) << "a member twice";
  const std::string x = R"("x":"ebVWLo_mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmQ")";
  const std::string okp = R"({"kty":"OKP","crv":"Ed25519",)" + x;
  EXPECT_FALSE(cn::parse_call_keys(R"({"keys":[)" + okp + "}]}", &why)) << "no kid";
  EXPECT_FALSE(cn::parse_call_keys(R"({"keys":[)" + okp + R"(,"kid":"a","alg":"ES256"}]})", &why));
  EXPECT_FALSE(cn::parse_call_keys(R"({"keys":[)" + okp + R"(,"kid":"a","use":"enc"}]})", &why));
  EXPECT_FALSE(cn::parse_call_keys(
      R"({"keys":[)" + okp + R"(,"kid":"a"},)" + okp + R"(,"kid":"a"}]})", &why))
      << "a kid twice";
  EXPECT_FALSE(
      cn::parse_call_keys(R"({"keys":[{"kty":"OKP","crv":"Ed25519","x":"AAAA","kid":"a"}]})", &why))
      << "x not 32 bytes";
  EXPECT_FALSE(
      cn::parse_call_keys(R"({"keys":[{"kty":"OKP","crv":"Ed25519",)"
                          R"("x":"ebVWLo_mVPlAeLES6KmLp5AfhTrmlb7X4OORC60ElmR","kid":"a"}]})",
                          &why))
      << "x's last character with stray low bits";
  EXPECT_FALSE(cn::parse_call_keys(R"({"keys":[)" + okp + R"(,"kid":"a","kid":"b"}]})", &why))
      << "a member of a key twice";
  const std::optional<cn::call_key_set> two =
      cn::parse_call_keys(R"({"keys":[{"kty":"RSA","n":"x","e":"AQAB","kid":"r"},)" + okp +
                              R"(,"kid":"a"},)" + okp + R"(,"kid":"b","alg":"EdDSA"}]})",
                          &why);
  ASSERT_TRUE(two) << why;
  ASSERT_EQ(two->keys.size(), 2u) << "the RSA key skipped";
  EXPECT_NE(two->find("a"), nullptr);
  EXPECT_NE(two->find("b"), nullptr);
  EXPECT_EQ(two->find("r"), nullptr);
}

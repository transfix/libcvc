#ifndef CVC_NET_CALL_TOKEN_H
#define CVC_NET_CALL_TOKEN_H

// cvc::net — call tokens (docs/roadmap/ARIADNE_CALLS.md §2.1, CR1). TX.WTF issues one to each
// member who accepts a call: a JWT (RFC 7519) signed with Ed25519 (`alg: EdDSA`, RFC 8037), with
// the header {"alg":"EdDSA","typ":"cvc-call+jwt","kid":...}. A relay admits the token's holder into
// the call's room (arisrv --call-keys); a member checks the others' tokens (CR3).
//
// The keys are a JWK Set (RFC 7517) of Ed25519 public keys, as TX.WTF publishes it at
// GET /calls/keys. Only EdDSA is accepted, and the algorithm comes from the key, never from the
// token's header. The signature is checked with the device keys' Ed25519 (OpenSSL,
// state_device_key.h): without it every token is refused.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace cvc {
namespace net {

// One Ed25519 public key of a JWK Set: its `kid`, and the 32 raw bytes of its `x`.
struct call_key {
  std::string kid;
  std::string key;
};

struct call_key_set {
  std::vector<call_key> keys;
  // The key named KID (32 raw bytes), or nullptr.
  const std::string *find(const std::string &kid) const;
};

// A JWK Set's text read: each key with `kty` OKP, `crv` Ed25519, an `x` of 32 bytes in base64url
// and a `kid` of 1 to 128 bytes. One that also says `alg` must say EdDSA, and one that says `use`
// must say sig. A key of another type is skipped. A set with no Ed25519 key is one (every token
// is refused under it: an operator revokes a key by leaving it out). nullopt, with ERROR, when the
// text is not a JSON object with a `keys` array, a member repeats, a kid repeats, or there are more
// than kCallKeysMax keys.
constexpr std::size_t kCallKeysMax = 64;
std::optional<call_key_set> parse_call_keys(const std::string &json, std::string *error = nullptr);

// What a call token says.
struct call_claims {
  std::string iss;  // the TX.WTF instance's base URL
  std::string aud;  // the relay's public URL
  std::string call; // the call id: 1 to 64 of [A-Za-z0-9_-]
  std::string sub;  // the member: a user id, or guest:<id>
  std::string name; // the name to show: at most 64 bytes of UTF-8
  bool guest = false;
  std::string dk;    // the member's device key for this relay: 32 raw bytes
  int max = 0;       // the call's member cap, 2 to 8
  std::string media; // "audio" or "video": the most the member may send
  std::int64_t iat = 0, exp = 0;
  std::string jti; // the token's unique id: 1 to 128 bytes
};

// The skew allowed on exp and iat, the longest life (exp - iat) and the longest token.
constexpr std::int64_t kCallTokenSkewS = 30;
constexpr std::int64_t kCallTokenLifeMaxS = 300;
constexpr std::size_t kCallTokenMax = 4096;

// The refusals a client is shown: `expired` (exp has passed), else `refused`. A relay adds `full`.
enum class call_token_status { ok, expired, refused };
const char *call_token_status_name(call_token_status s) noexcept;

struct call_token_check {
  call_token_status status = call_token_status::refused;
  std::string why;       // for the log, on a refusal
  bool verified = false; // its signature verified (the claims below are TX.WTF's)
  // The claims. On a refusal they are what could be read, unverified, for the log line (the call
  // id and the sub), and may be empty.
  call_claims claims;
};

// Check JWT against KEYS at NOW_S (Unix seconds), in order:
//   1. its form (three base64url parts of at most kCallTokenMax bytes in all, JSON objects whose
//      members don't repeat), `alg` EdDSA, `typ` cvc-call+jwt, no `crit`, and a `kid` in KEYS;
//   2. the Ed25519 signature, under that key, over the header and the payload as sent;
//   3. `iss` equal to ISSUER and `aud` (a string) equal to AUDIENCE; `exp` not passed and `iat`
//      (and an `nbf`) not in the future, each with kCallTokenSkewS of skew, all from 0 to 2^40;
//      `exp - iat` from 1 to kCallTokenLifeMaxS;
//   4. each claim's form, as call_claims says.
// A `jti` used before is the caller's to refuse (a relay keeps each until its exp).
call_token_check check_call_token(const std::string &jwt, const call_key_set &keys,
                                  const std::string &issuer, const std::string &audience,
                                  std::int64_t now_s);

// The longest a member takes a peer's token after its exp (ARIADNE_CALLS.md §4.2): a day.
constexpr std::int64_t kCallTokenMaxAgeS = 24 * 3600;

// A peer's token, as a member of call CALL takes it (§4.2): check_call_token's steps, except that
// iat, nbf and the jti are not checked against the time (the relay did, at admission, and exp
// bounds admission only), and exp may have passed by up to kCallTokenMaxAgeS. Its call must be
// CALL. A member removed by TX.WTF can be readmitted by a misbehaving relay within that bound,
// since members see no revocations.
call_token_check check_call_token_member(const std::string &jwt, const call_key_set &keys,
                                         const std::string &issuer, const std::string &audience,
                                         const std::string &call, std::int64_t now_s);

// The call id JWT's claims name, unverified (a client opening the call's link names its room by
// it; the relay checks the token): "" when it names none of the form call_claims says.
std::string call_token_call(const std::string &jwt);
// Its audience, unverified (a member checks its own token with it, and its peers' against it): ""
// when it names none.
std::string call_token_audience(const std::string &jwt);

} // namespace net
} // namespace cvc

#endif // CVC_NET_CALL_TOKEN_H

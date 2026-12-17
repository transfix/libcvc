// cvc::net — call tokens. See inc/cvc/net/call_token.h.

#include "json_lite.h"

#include <cvc/net/call_token.h>
#include <cvc/net/oidc.h>               // base64url_decode
#include <cvc/state/state_device_key.h> // verify_device_proof: the Ed25519 check
#include <set>

namespace cvc {
namespace net {

namespace {

constexpr std::size_t kKeyBytes = 32;
constexpr std::size_t kSignatureBytes = 64;
constexpr std::size_t kKidMax = 128;
constexpr std::size_t kCallIdMax = 64;
constexpr std::size_t kSubMax = 128;
constexpr std::size_t kNameMax = 64;
constexpr std::size_t kJtiMax = 128;

bool base64url_char(char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
         c == '_';
}

int base64url_value(char c) {
  if (c >= 'A' && c <= 'Z')
    return c - 'A';
  if (c >= 'a' && c <= 'z')
    return c - 'a' + 26;
  if (c >= '0' && c <= '9')
    return c - '0' + 52;
  return c == '-' ? 62 : 63;
}

// TEXT decoded when it is base64url without padding, as JWS and JWK write it, in its one canonical
// spelling (the bits past the last whole byte zero); nullopt otherwise.
std::optional<std::string> strict_base64url(const std::string &text) {
  for (char c : text)
    if (!base64url_char(c))
      return std::nullopt;
  const std::size_t tail = text.size() % 4;
  if (tail == 1) // no whole byte in the last character
    return std::nullopt;
  if (tail != 0 && (base64url_value(text.back()) & (tail == 2 ? 0x0F : 0x03)) != 0)
    return std::nullopt;
  return oidc::base64url_decode(text);
}

// Whether object V names each member once (json_lite keeps the last of a repeated one, and another
// reader might keep the first).
bool unique_members(const json_lite::Value &v) {
  std::set<std::string> seen;
  for (const json_lite::Value::Member &m : v.members)
    if (!seen.insert(m.first).second)
      return false;
  return true;
}

// The latest time a token may name: 2^40 s is some 34,800 years, so sums and differences of two
// of them never overflow.
constexpr std::int64_t kTimeMax = std::int64_t(1) << 40;

// Whether S is at most MAX bytes of valid UTF-8 with no control character (C0, DEL or C1).
bool clean_text(const std::string &s, std::size_t max) {
  if (s.size() > max)
    return false;
  for (std::size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      if (c < 0x20 || c == 0x7F)
        return false;
      ++i;
      continue;
    }
    std::size_t n = 0;
    std::uint32_t cp = 0;
    if ((c & 0xE0) == 0xC0) {
      n = 1;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      n = 2;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      n = 3;
      cp = c & 0x07;
    } else {
      return false;
    }
    if (i + n >= s.size()) // the sequence runs past the end
      return false;
    for (std::size_t k = 1; k <= n; ++k) {
      const unsigned char d = static_cast<unsigned char>(s[i + k]);
      if ((d & 0xC0) != 0x80)
        return false;
      cp = (cp << 6) | (d & 0x3F);
    }
    // Overlong forms, surrogates, past U+10FFFF and the C1 controls.
    if ((n == 1 && cp < 0x80) || (n == 2 && cp < 0x800) || (n == 3 && cp < 0x10000) ||
        (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF || (cp >= 0x80 && cp <= 0x9F))
      return false;
    i += n + 1;
  }
  return true;
}

bool valid_call_id(const std::string &id) {
  if (id.empty() || id.size() > kCallIdMax)
    return false;
  for (char c : id)
    if (!base64url_char(c))
      return false;
  return true;
}

// A JSON whole number that fits.
std::optional<std::int64_t> whole(const json_lite::Value *v) {
  if (!v || v->kind != json_lite::Value::Kind::number || !v->integral)
    return std::nullopt;
  return v->i;
}

std::optional<std::string> text(const json_lite::Value *v) {
  if (!v || !v->is_string())
    return std::nullopt;
  return v->str;
}

} // namespace

const std::string *call_key_set::find(const std::string &kid) const {
  for (const call_key &k : keys)
    if (k.kid == kid)
      return &k.key;
  return nullptr;
}

std::optional<call_key_set> parse_call_keys(const std::string &json, std::string *error) {
  const auto fail = [error](const std::string &why) -> std::optional<call_key_set> {
    if (error)
      *error = why;
    return std::nullopt;
  };
  std::string why;
  const std::optional<json_lite::Value> doc = json_lite::parse(json, &why);
  if (!doc)
    return fail("not JSON: " + why);
  const json_lite::Value *list = doc->is_object() ? doc->get("keys") : nullptr;
  if (!list || list->kind != json_lite::Value::Kind::array)
    return fail("not a JWK Set: no \"keys\" array");
  if (!unique_members(*doc))
    return fail("a member of the set repeats");
  call_key_set out;
  std::set<std::string> kids;
  for (const json_lite::Value &k : list->items) {
    if (!k.is_object())
      return fail("a key is not a JSON object");
    if (!unique_members(k))
      return fail("a member of a key repeats");
    if (k.string_at("kty").value_or("") != "OKP" || k.string_at("crv").value_or("") != "Ed25519")
      continue; // another type of key: not a call key, and not an error
    const std::string kid = k.string_at("kid").value_or("");
    if (kid.empty() || kid.size() > kKidMax || !clean_text(kid, kKidMax))
      return fail("an Ed25519 key has no kid, or one that is not 1 to 128 bytes of text");
    if (const std::optional<std::string> alg = k.string_at("alg"); alg && *alg != "EdDSA")
      return fail("key " + kid + " says alg " + *alg + ", not EdDSA");
    if (const std::optional<std::string> use = k.string_at("use"); use && *use != "sig")
      return fail("key " + kid + " says use " + *use + ", not sig");
    const std::optional<std::string> x = strict_base64url(k.string_at("x").value_or(""));
    if (!x || x->size() != kKeyBytes)
      return fail("key " + kid + " has no x of 32 bytes in base64url");
    if (!kids.insert(kid).second)
      return fail("kid " + kid + " repeats");
    if (out.keys.size() == kCallKeysMax)
      return fail("more than 64 keys");
    out.keys.push_back({kid, *x});
  }
  return out; // with no key every token is refused: how a key is revoked
}

const char *call_token_status_name(call_token_status s) noexcept {
  switch (s) {
  case call_token_status::ok:
    return "ok";
  case call_token_status::expired:
    return "expired";
  case call_token_status::refused:
    break;
  }
  return "refused";
}

namespace {

// check_call_token, as the relay admits (MEMBER_CALL null), or as a member takes a peer's token in
// call *MEMBER_CALL (check_call_token_member): then no iat, nbf or jti, and exp only within
// kCallTokenMaxAgeS.
call_token_check check(const std::string &jwt, const call_key_set &keys, const std::string &issuer,
                       const std::string &audience, std::int64_t now_s,
                       const std::string *member_call) {
  call_token_check out;
  const auto refuse = [&out](std::string why) {
    out.status = call_token_status::refused;
    out.why = std::move(why);
    return out;
  };
  // 1. Its form: three base64url parts, a JSON object in each of the first two.
  if (jwt.empty() || jwt.size() > kCallTokenMax)
    return refuse("not 1 to 4096 bytes");
  const std::size_t a = jwt.find('.');
  const std::size_t b = a == std::string::npos ? a : jwt.find('.', a + 1);
  if (b == std::string::npos || jwt.find('.', b + 1) != std::string::npos || a == 0 || b == a + 1 ||
      b + 1 == jwt.size())
    return refuse("not a JWS in compact form (three parts)");
  const std::optional<std::string> header = strict_base64url(jwt.substr(0, a));
  const std::optional<std::string> payload = strict_base64url(jwt.substr(a + 1, b - a - 1));
  const std::optional<std::string> signature = strict_base64url(jwt.substr(b + 1));
  if (!header || !payload || !signature)
    return refuse("a part is not base64url");
  const std::optional<json_lite::Value> h = json_lite::parse(*header);
  const std::optional<json_lite::Value> p = json_lite::parse(*payload);
  if (!h || !h->is_object() || !p || !p->is_object())
    return refuse("its header or claims are not JSON objects");
  if (!unique_members(*h) || !unique_members(*p))
    return refuse("a member of its header or claims repeats");
  // What the claims say, unverified until the signature checks, for a refusal's log line.
  if (const std::optional<std::string> call = text(p->get("call")); call && valid_call_id(*call))
    out.claims.call = *call;
  if (const std::optional<std::string> sub = text(p->get("sub")); sub && clean_text(*sub, kSubMax))
    out.claims.sub = *sub;
  if (text(h->get("alg")).value_or("") != "EdDSA")
    return refuse("alg is not EdDSA");
  if (text(h->get("typ")).value_or("") != "cvc-call+jwt")
    return refuse("typ is not cvc-call+jwt");
  if (h->get("crit"))
    return refuse("it has crit");
  const std::string kid = text(h->get("kid")).value_or("");
  const std::string *key = kid.empty() ? nullptr : keys.find(kid);
  if (!key)
    return refuse("kid '" + (clean_text(kid, kKidMax) ? kid : std::string("?")) +
                  "' is not one of the call keys");
  // 2. The signature, over the first two parts as sent.
  if (signature->size() != kSignatureBytes ||
      !verify_device_proof(*key, jwt.substr(0, b), *signature))
    return refuse("the signature does not verify");
  out.verified = true;
  // 3. Who it is from and for, and when.
  if (text(p->get("iss")).value_or("") != issuer)
    return refuse("iss is not " + issuer);
  if (text(p->get("aud")).value_or("") != audience)
    return refuse("aud is not " + audience);
  const std::optional<std::int64_t> iat = whole(p->get("iat"));
  const std::optional<std::int64_t> exp = whole(p->get("exp"));
  if (!iat || !exp || *iat < 0 || *exp < 0 || *iat >= kTimeMax || *exp >= kTimeMax)
    return refuse("iat or exp is not a whole number of seconds from 0 to 2^40");
  if (*exp <= *iat || *exp - *iat > kCallTokenLifeMaxS)
    return refuse("exp - iat is not 1 to 300 s");
  if (member_call) {
    // exp bounds admission, which the relay checked: a member takes a peer admitted earlier,
    // within a bound, so an old token is not replayed across days.
    if (now_s > *exp + kCallTokenMaxAgeS)
      return refuse("exp is more than 24 h past");
  } else if (now_s > *exp + kCallTokenSkewS) {
    out.status = call_token_status::expired;
    out.why = "exp has passed";
    return out;
  }
  if (!member_call && *iat - kCallTokenSkewS > now_s)
    return refuse("iat is in the future");
  if (const json_lite::Value *nbf = p->get("nbf")) {
    const std::optional<std::int64_t> n = whole(nbf);
    if (!n || *n >= kTimeMax || (!member_call && *n - kCallTokenSkewS > now_s))
      return refuse(member_call ? "nbf is not a whole number of seconds from 0 to 2^40"
                                : "nbf is in the future");
  }
  // 4. The rest of the claims.
  call_claims c;
  c.iss = issuer;
  c.aud = audience;
  c.iat = *iat;
  c.exp = *exp;
  c.call = text(p->get("call")).value_or("");
  if (!valid_call_id(c.call))
    return refuse("call is not 1 to 64 of [A-Za-z0-9_-]");
  if (member_call && c.call != *member_call)
    return refuse("call is not " + *member_call);
  c.sub = text(p->get("sub")).value_or("");
  if (c.sub.empty() || !clean_text(c.sub, kSubMax))
    return refuse("sub is not 1 to 128 bytes of text");
  const std::optional<std::string> name = text(p->get("name"));
  if (!name || !clean_text(*name, kNameMax))
    return refuse("name is not at most 64 bytes of text");
  c.name = *name;
  const json_lite::Value *guest = p->get("guest");
  if (!guest || guest->kind != json_lite::Value::Kind::boolean)
    return refuse("guest is not true or false");
  c.guest = guest->b;
  const std::optional<std::string> dk = strict_base64url(text(p->get("dk")).value_or(""));
  if (!dk || dk->size() != kKeyBytes)
    return refuse("dk is not 32 bytes in base64url");
  c.dk = *dk;
  const std::optional<std::int64_t> max = whole(p->get("max"));
  if (!max || *max < 2 || *max > 8)
    return refuse("max is not 2 to 8");
  c.max = static_cast<int>(*max);
  c.media = text(p->get("media")).value_or("");
  if (c.media != "audio" && c.media != "video")
    return refuse("media is not audio or video");
  c.jti = text(p->get("jti")).value_or("");
  if (c.jti.empty() || !clean_text(c.jti, kJtiMax))
    return refuse("jti is not 1 to 128 bytes of text");
  out.status = call_token_status::ok;
  out.why.clear();
  out.claims = std::move(c);
  return out;
}

} // namespace

call_token_check check_call_token(const std::string &jwt, const call_key_set &keys,
                                  const std::string &issuer, const std::string &audience,
                                  std::int64_t now_s) {
  return check(jwt, keys, issuer, audience, now_s, nullptr);
}

call_token_check check_call_token_member(const std::string &jwt, const call_key_set &keys,
                                         const std::string &issuer, const std::string &audience,
                                         const std::string &call, std::int64_t now_s) {
  return check(jwt, keys, issuer, audience, now_s, &call);
}

std::string call_token_call(const std::string &jwt) {
  const std::size_t a = jwt.find('.');
  const std::size_t b = a == std::string::npos ? a : jwt.find('.', a + 1);
  if (b == std::string::npos || jwt.size() > kCallTokenMax)
    return std::string();
  const std::optional<std::string> payload = strict_base64url(jwt.substr(a + 1, b - a - 1));
  const std::optional<json_lite::Value> p = payload ? json_lite::parse(*payload) : std::nullopt;
  if (!p || !p->is_object())
    return std::string();
  const std::string call = text(p->get("call")).value_or("");
  return valid_call_id(call) ? call : std::string();
}

std::string call_token_audience(const std::string &jwt) {
  const std::size_t a = jwt.find('.');
  const std::size_t b = a == std::string::npos ? a : jwt.find('.', a + 1);
  if (b == std::string::npos || jwt.size() > kCallTokenMax)
    return std::string();
  const std::optional<std::string> payload = strict_base64url(jwt.substr(a + 1, b - a - 1));
  const std::optional<json_lite::Value> p = payload ? json_lite::parse(*payload) : std::nullopt;
  if (!p || !p->is_object())
    return std::string();
  return text(p->get("aud")).value_or("");
}

} // namespace net
} // namespace cvc

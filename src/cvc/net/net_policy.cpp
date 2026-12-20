// cvc::net — origins, the allowlist and the policy file. See inc/cvc/net/net_policy.h.

#include <algorithm>
#include <array>
#include <cstdint>
#include <cvc/net/net_policy.h>
#include <cvc/net/oidc.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#if !defined(__EMSCRIPTEN__) && !defined(__wasi__)
#include <boost/asio/ip/address.hpp>
#endif

#ifdef __EMSCRIPTEN__
#include <cstdlib>
#include <emscripten/emscripten.h>

// The page's origin, malloc'd (the caller frees it). `location` exists on the main thread and in
// workers alike (WorkerLocation). The same string-return pattern as cvcGL's clipboard. Only ==
// here: clang-format and the preprocessor both read the body as C++, and split !== into "!= =".
EM_JS(char *, cvc_net_page_origin, (), {
  var o = (typeof location == "object" && location && location.origin) ? location.origin : "";
  var n = lengthBytesUTF8(o) + 1;
  var p = _malloc(n);
  stringToUTF8(o, p, n);
  return p;
});
#endif

namespace cvc {
namespace net {

namespace {

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

std::string lowered(std::string s) {
  for (char &c : s)
    c = lower(c);
  return s;
}

// A socket's port is never a default: 0 (none) for tcp and tcps.
int default_port(const std::string &scheme) {
  return scheme == "https" ? 443 : scheme == "http" ? 80 : 0;
}

// What parse() takes: http(s) URLs, socket (tcp, tcps) ones, and a socket wildcard's "*" host.
enum : unsigned { kHttp = 1, kSocket = 2, kWildcard = 4 };

bool fail(std::string *error, std::string message) {
  if (error)
    *error = std::move(message);
  return false;
}

bool host_char(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.';
}

bool hex_or_colon(char c) {
  return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == ':' || c == '.';
}

// Split "scheme://authority<rest>" and check the authority. `rest` is what follows it (a path,
// query or fragment, starting with '/', '?' or '#'), or "". `kinds` says which schemes it takes.
std::optional<Origin> parse(const std::string &url, std::string *rest, std::string *error,
                            unsigned kinds = kHttp) {
  const char *what = kinds & kHttp
                         ? (kinds & kSocket ? "an http(s), tcp or tcps origin" : "an http(s) URL")
                         : "a tcp:// or tcps:// URL";
  for (unsigned char c : url)
    if (c <= 0x20 || c == 0x7f || c == '\\') {
      fail(error, "a URL may not hold spaces, control bytes or backslashes");
      return std::nullopt;
    }
  const std::size_t sep = url.find("://");
  if (sep == std::string::npos || sep == 0) {
    fail(error, "'" + url + "' is not " + what);
    return std::nullopt;
  }
  Origin o;
  o.scheme = lowered(url.substr(0, sep));
  const bool http = o.scheme == "http" || o.scheme == "https";
  if (!((http && (kinds & kHttp)) || (o.socket() && (kinds & kSocket)))) {
    fail(error, "'" + url + "' is not " + what);
    return std::nullopt;
  }
  const std::size_t start = sep + 3;
  const std::size_t end = std::min(url.find_first_of("/?#", start), url.size());
  const std::string authority = url.substr(start, end - start);
  if (rest)
    *rest = url.substr(end);
  if (authority.find('@') != std::string::npos) {
    fail(error, "'" + url + "' has user info; a URL may not carry credentials");
    return std::nullopt;
  }
  std::string host = authority, port;
  // tcp://*, tcps://* and https://*: any public address (http has none)
  if (authority == "*" && (o.socket() || o.scheme == "https") && (kinds & kWildcard)) {
    o.host = "*";
    o.port = 0;
    return o;
  }
  if (!authority.empty() && authority[0] == '[') { // [IPv6]
    const std::size_t close = authority.find(']');
    if (close == std::string::npos) {
      fail(error, "'" + url + "' has an unterminated IPv6 address");
      return std::nullopt;
    }
    host = lowered(authority.substr(0, close + 1));
    const std::string after = authority.substr(close + 1);
    if (!after.empty() && after[0] != ':') {
      fail(error, "'" + url + "' has a malformed host");
      return std::nullopt;
    }
    if (!after.empty())
      port = after.substr(1);
    if (host.size() < 3 || !std::all_of(host.begin() + 1, host.end() - 1, hex_or_colon)) {
      fail(error, "'" + url + "' has a malformed IPv6 address");
      return std::nullopt;
    }
  } else {
    const std::size_t colon = authority.rfind(':');
    if (colon != std::string::npos) {
      host = authority.substr(0, colon);
      port = authority.substr(colon + 1);
    }
    host = lowered(host);
    if (host.empty() || !std::all_of(host.begin(), host.end(), host_char) || host.front() == '.' ||
        host.find("..") != std::string::npos) {
      fail(error, "'" + url + "' has a malformed host (use the punycode form of a non-ASCII name)");
      return std::nullopt;
    }
  }
  o.host = std::move(host);
  o.port = default_port(o.scheme);
  if (port.empty() && o.socket()) {
    fail(error, "'" + url + "' has no port (a " + o.scheme + ":// origin always names one)");
    return std::nullopt;
  }
  if (!port.empty()) {
    if (port.size() > 5 ||
        !std::all_of(port.begin(), port.end(), [](char c) { return c >= '0' && c <= '9'; })) {
      fail(error, "'" + url + "' has a malformed port");
      return std::nullopt;
    }
    const int p = std::stoi(port);
    if (p < 1 || p > 65535) {
      fail(error, "'" + url + "' has a port outside 1-65535");
      return std::nullopt;
    }
    o.port = p;
  }
  return o;
}

std::string trimmed(const std::string &s) {
  const std::size_t b = s.find_first_not_of(" \t\r");
  if (b == std::string::npos)
    return std::string();
  const std::size_t e = s.find_last_not_of(" \t\r");
  return s.substr(b, e - b + 1);
}

} // namespace

std::string Origin::str() const {
  std::string s = scheme + "://" + host;
  if (!wildcard() && port != default_port(scheme))
    s += ":" + std::to_string(port);
  return s;
}

std::optional<Origin> parse_origin(const std::string &url, std::string *error) {
  return parse(url, nullptr, error);
}

std::optional<Origin> parse_origin_spec(const std::string &spec, std::string *error) {
  std::string rest;
  std::optional<Origin> o = parse(spec, &rest, error, kHttp | kSocket | kWildcard);
  if (o && !rest.empty() && rest != "/") {
    fail(error, "'" + spec + "' is a URL, not an origin (write scheme://host[:port])");
    return std::nullopt;
  }
  return o;
}

std::optional<Origin> parse_socket_url(const std::string &url, std::string *error) {
  std::string rest;
  std::optional<Origin> o = parse(url, &rest, error, kSocket);
  if (o && !rest.empty() && rest != "/") {
    fail(error, "'" + url + "' has a path; a socket's URL is tcp://host:port or tcps://host:port");
    return std::nullopt;
  }
  return o;
}

#if !defined(__EMSCRIPTEN__) && !defined(__wasi__)
namespace {

// An IPv4 address (as a host-order number) in a non-public block: the special-purpose registry's
// (RFC 6890 and its updates) blocks that are not globally reachable.
bool special_v4(std::uint32_t a) {
  struct block {
    std::uint32_t net;
    int bits;
  };
  static constexpr std::array<block, 15> kBlocks{{
      {0x00000000, 8},  // 0.0.0.0/8, "this network"
      {0x0A000000, 8},  // 10.0.0.0/8, private
      {0x64400000, 10}, // 100.64.0.0/10, shared (CGNAT)
      {0x7F000000, 8},  // 127.0.0.0/8, loopback
      {0xA9FE0000, 16}, // 169.254.0.0/16, link-local (and 169.254.169.254, cloud metadata)
      {0xAC100000, 12}, // 172.16.0.0/12, private
      {0xC0000000, 24}, // 192.0.0.0/24, protocol assignments
      {0xC0000200, 24}, // 192.0.2.0/24, documentation
      {0xC0586300, 24}, // 192.88.99.0/24, the old 6to4 relays
      {0xC0A80000, 16}, // 192.168.0.0/16, private
      {0xC6120000, 15}, // 198.18.0.0/15, benchmarking
      {0xC6336400, 24}, // 198.51.100.0/24, documentation
      {0xCB007100, 24}, // 203.0.113.0/24, documentation
      {0xE0000000, 4},  // 224.0.0.0/4, multicast
      {0xF0000000, 4},  // 240.0.0.0/4, reserved, and 255.255.255.255, broadcast
  }};
  for (const block &b : kBlocks)
    if ((a >> (32 - b.bits)) == (b.net >> (32 - b.bits)))
      return true;
  return false;
}

std::optional<boost::asio::ip::address> address_of(std::string text) {
  if (text.size() > 2 && text.front() == '[' && text.back() == ']')
    text = text.substr(1, text.size() - 2);
  boost::system::error_code ec;
  const boost::asio::ip::address a = boost::asio::ip::make_address(text, ec);
  if (ec)
    return std::nullopt;
  return a;
}

} // namespace

bool public_address(const std::string &address) {
  const std::optional<boost::asio::ip::address> a = address_of(address);
  if (!a)
    return false;
  if (a->is_v4())
    return !special_v4(a->to_v4().to_uint());
  const boost::asio::ip::address_v6 v6 = a->to_v6();
  const boost::asio::ip::address_v6::bytes_type b = v6.to_bytes();
  // An IPv4 address mapped (::ffff:a.b.c.d) or translated (64:ff9b::a.b.c.d, NAT64) is judged as
  // that address.
  const bool mapped = v6.is_v4_mapped();
  const bool nat64 = b[0] == 0x00 && b[1] == 0x64 && b[2] == 0xff && b[3] == 0x9b &&
                     std::all_of(b.begin() + 4, b.begin() + 12, [](unsigned char c) { return !c; });
  if (mapped || nat64)
    return !special_v4((std::uint32_t(b[12]) << 24) | (std::uint32_t(b[13]) << 16) |
                       (std::uint32_t(b[14]) << 8) | std::uint32_t(b[15]));
  if (v6.is_unspecified() || v6.is_loopback() || v6.is_multicast())
    return false;
  if ((b[0] & 0xfe) == 0xfc) // fc00::/7, unique local (fd00:ec2::254, a cloud's metadata, in it)
    return false;
  if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80) // fe80::/10, link-local
    return false;
  if (b[0] == 0xfe && (b[1] & 0xc0) == 0xc0) // fec0::/10, the old site-local
    return false;
  if (b[0] == 0x20 && b[1] == 0x01 && b[2] == 0x0d && b[3] == 0xb8) // 2001:db8::/32, documentation
    return false;
  if (b[0] == 0x01 && std::all_of(b.begin() + 1, b.begin() + 8, [](unsigned char c) { return !c; }))
    return false; // 100::/64, discard
  // Anything else unassigned (outside 2000::/3) is not reachable either.
  return (b[0] & 0xe0) == 0x20;
}

namespace {
bool same_address(const std::string &host, const std::string &address) {
  const std::optional<boost::asio::ip::address> h = address_of(host), a = address_of(address);
  return h && a && *h == *a;
}
} // namespace
#else
bool public_address(const std::string &) { return false; }
namespace {
bool same_address(const std::string &, const std::string &) { return false; }
} // namespace
#endif

bool NetPolicy::allows_any_https() const { return allows(Origin{"https", "*", 0}); }

bool NetPolicy::allows_request(const std::string &url, std::string *why, bool *public_only) const {
  if (public_only)
    *public_only = false;
  const std::optional<Origin> o = parse_origin(url, why);
  if (!o)
    return false;
  if (allows(*o))
    return true;
#if !defined(__EMSCRIPTEN__)
  if (o->scheme == "https" && allows_any_https()) {
    if (public_only)
      *public_only = true;
    return true;
  }
#endif
  return fail(why, o->str() + " is not an origin this host allows");
}

std::string request_address_refusal(const Origin &o, const std::string &address) {
  if (public_address(address))
    return std::string();
  const bool v6 = address.find(':') != std::string::npos;
  const Origin line{o.scheme, v6 ? "[" + address + "]" : address, o.port};
  return o.str() + " resolved to " + address +
         ", which is not a public address: https://* reaches public addresses only, and this one "
         "only an allow line naming it (allow " +
         line.str() + ")";
}

std::string browser_policy_warning(const NetPolicy &policy) {
  if (!policy.allows_any_https())
    return std::string();
  return "allow https://* has no effect in a browser, whose page cannot see the addresses a name "
         "resolves to: name each origin it may reach";
}

bool NetPolicy::allows_socket(const Origin &o) const {
  if (!o.socket() || o.wildcard())
    return false;
  return allows(o) || allows(Origin{o.scheme, "*", 0});
}

bool NetPolicy::allows_socket_address(const Origin &o, const std::string &address,
                                      std::string *why) const {
  if (!allows_socket(o))
    return fail(why, o.str() + " is not an origin this host allows");
  if (public_address(address))
    return true;
  if (allows(o) && same_address(o.host, address))
    return true;
  const bool v6 = address.find(':') != std::string::npos;
  return fail(why, address +
                       " is not a public address, and only an allow line naming it reaches "
                       "it (allow " +
                       o.scheme + "://" + (v6 ? "[" + address + "]" : address) + ":" +
                       std::to_string(o.port) + ")");
}

void NetPolicy::allow(const Origin &o) {
  if (!allows(o))
    allowed_.push_back(o);
}

bool NetPolicy::allows(const Origin &o) const {
  return std::find(allowed_.begin(), allowed_.end(), o) != allowed_.end();
}

bool NetPolicy::allows_url(const std::string &url, std::string *why) const {
  const std::optional<Origin> o = parse_origin(url, why);
  if (!o)
    return false;
  if (!allows(*o))
    return fail(why, o->str() + " is not an origin this host allows");
  return true;
}

void NetPolicy::bind_credential(const std::string &name, const Origin &o) {
  std::vector<Origin> &v = bindings_[name];
  if (std::find(v.begin(), v.end(), o) == v.end())
    v.push_back(o);
}

std::string NetPolicy::add_oidc_issuer(const std::string &issuer,
                                       const std::vector<Origin> &endpoint_origins) {
  if (const std::string why = oidc::check_issuer(issuer); !why.empty())
    return why;
  OidcIssuer *entry = nullptr;
  for (OidcIssuer &i : oidc_)
    if (i.issuer == issuer)
      entry = &i;
  if (!entry) {
    oidc_.push_back(OidcIssuer{issuer, {}, {}});
    entry = &oidc_.back();
  }
  allow(*parse_origin(issuer));
  for (const Origin &o : endpoint_origins) {
    allow(o);
    if (std::find(entry->endpoint_origins.begin(), entry->endpoint_origins.end(), o) ==
        entry->endpoint_origins.end())
      entry->endpoint_origins.push_back(o);
  }
  return std::string();
}

std::string NetPolicy::set_oidc_client(const std::string &issuer, const std::string &client_id) {
  if (client_id.empty() || client_id.size() > 255 ||
      std::any_of(client_id.begin(), client_id.end(), [](char c) {
        return static_cast<unsigned char>(c) <= 0x20 || static_cast<unsigned char>(c) >= 0x7F;
      }))
    return "a client_id is 1-255 printable characters with no space";
  if (const std::string why = add_oidc_issuer(issuer); !why.empty())
    return why;
  for (OidcIssuer &i : oidc_)
    if (i.issuer == issuer)
      i.client_id = client_id;
  return std::string();
}

const OidcIssuer *NetPolicy::oidc_issuer(const std::string &issuer) const {
  for (const OidcIssuer &i : oidc_)
    if (i.issuer == issuer)
      return &i;
  return nullptr;
}

std::string NetPolicy::set_media_relay(const std::string &url, const std::string &credential) {
  if (!relay_.empty())
    return "a second media-relay (one relay per host)";
  std::string why;
  const std::optional<Origin> o = parse_origin(url, &why);
  if (!o)
    return "media-relay: " + why;
  if (o->scheme != "http" && o->scheme != "https")
    return "media-relay takes an http(s) URL";
  const std::size_t path = url.find('/', url.find("//") + 2);
  if (path == std::string::npos)
    return "media-relay: '" + url + "' needs a path (https://hub.example/media/)";
  if (url.find_first_of("?#") != std::string::npos)
    return "media-relay: '" + url + "' has a query";
  if (credential.empty() || credential.size() > 64 ||
      credential.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz"
                                   "0123456789._-") != std::string::npos)
    return "media-relay: '" + credential + "' is not a credential name (1-64 of A-Z a-z 0-9 . _ -)";
  relay_.url = url.back() == '/' ? url : url + "/";
  relay_.credential = credential;
  return std::string();
}

bool parse_net_policy(const std::string &text, NetPolicy &into, std::string *error,
                      const std::string &source) {
  std::istringstream in(text);
  std::string line;
  for (int n = 1; std::getline(in, line); ++n) {
    if (const std::size_t hash = line.find('#'); hash != std::string::npos)
      line.resize(hash);
    std::istringstream words(trimmed(line));
    std::vector<std::string> w;
    for (std::string word; words >> word;)
      w.push_back(word);
    if (w.empty())
      continue;
    const std::string where = source + ":" + std::to_string(n) + ": ";
    std::string why;
    if (w[0] == "allow") {
      if (w.size() != 2)
        return fail(error, where + "allow takes one origin");
      const std::optional<Origin> o = parse_origin_spec(w[1], &why);
      if (!o)
        return fail(error, where + why);
      into.allow(*o);
    } else if (w[0] == "credential") {
      if (w.size() < 3)
        return fail(error, where + "credential takes a name and at least one origin");
      for (std::size_t i = 2; i < w.size(); ++i) {
        const std::optional<Origin> o = parse_origin_spec(w[i], &why);
        if (!o)
          return fail(error, where + why);
        if (o->socket())
          return fail(error, where + "a credential is bound to http(s) origins, not " + w[i]);
        if (o->wildcard())
          return fail(error, where + "a credential is never bound to a wildcard (" + w[i] +
                                 "): name each origin it may go to");
        into.bind_credential(w[1], *o);
      }
    } else if (w[0] == "oidc") {
      if (w.size() < 2)
        return fail(error, where + "oidc takes an issuer, then any endpoint origins");
      std::vector<Origin> origins;
      for (std::size_t i = 2; i < w.size(); ++i) {
        const std::optional<Origin> o = parse_origin_spec(w[i], &why);
        if (!o)
          return fail(error, where + why);
        if (o->socket() || o->wildcard())
          return fail(error, where + "an issuer's endpoints are http(s) origins, not " + w[i]);
        origins.push_back(*o);
      }
      if (const std::string bad = into.add_oidc_issuer(w[1], origins); !bad.empty())
        return fail(error, where + bad);
    } else if (w[0] == "oidc-client") {
      if (w.size() != 3)
        return fail(error, where + "oidc-client takes an issuer and a client_id");
      if (const std::string bad = into.set_oidc_client(w[1], w[2]); !bad.empty())
        return fail(error, where + bad);
    } else if (w[0] == "user-links") {
      if (w.size() != 2 || (w[1] != "allowlist" && w[1] != "any"))
        return fail(error, where + "user-links takes allowlist or any");
      if (w[1] == "allowlist")
        into.keep_user_links_to_allowlist();
    } else if (w[0] == "media-relay") {
      if (w.size() != 3)
        return fail(error, where + "media-relay takes a URL and a credential name");
      if (const std::string bad = into.set_media_relay(w[1], w[2]); !bad.empty())
        return fail(error, where + bad);
    } else {
      return fail(error, where + "unknown directive '" + w[0] +
                             "' (allow, credential, oidc, oidc-client, user-links or media-relay)");
    }
  }
  return true;
}

bool load_net_policy_file(const std::string &path, NetPolicy &into, std::string *error) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return fail(error, "cannot read the net policy '" + path + "'");
  std::ostringstream text;
  text << in.rdbuf();
  return parse_net_policy(text.str(), into, error, path);
}

std::string page_origin() {
#ifdef __EMSCRIPTEN__
  char *s = cvc_net_page_origin();
  std::string out = s ? s : "";
  std::free(s);
  return parse_origin_spec(out) ? out : std::string();
#else
  return std::string();
#endif
}

} // namespace net
} // namespace cvc

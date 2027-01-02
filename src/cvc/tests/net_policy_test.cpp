// cvc::net's network policy and credential store (docs/ARIADNE.md §10.3), none of it needing the
// external network:
//   - origins and the policy file: what parses, what is refused, and the errors;
//   - sockets' origins (tcp, tcps, their wildcards) and the public addresses they may reach;
//   - https://*: requests to any https origin, at public addresses only, each hop checked, and
//     (with OpenSSL, CVC_NET_POLICY_HAVE_TLS) libcurl refusing a private address before it
//     connects;
//   - send(req, policy): a refused origin is never dispatched, and redirects are followed here,
//     each hop checked (a fake transport for the rules, two localhost servers end to end);
//   - start(req[, policy]): the same without blocking, on a transport that answers later (the
//     browser's fetch without threads), and abort();
//   - CredentialStore: binding, capture, forget and clear, and its file (owner-only, round trip);
//   - take_json_string / redact: the capture's JSON scan and the blanking.

#include "local_http_server.h"
#if CVC_NET_POLICY_HAVE_TLS
#include "local_https_server.h" // https://* against loopback servers, through libcurl
#endif

#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/net/credentials.h>
#include <cvc/net/http_client.h>
#include <cvc/net/net_policy.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#endif

using cvc::net::CredentialStore;
using cvc::net::HttpRequest;
using cvc::net::HttpResponse;
using cvc::net::NetPolicy;
using cvc::net::Origin;
using cvc_test::LocalHttpServer;

namespace fs = std::filesystem;

namespace {

Origin origin(const std::string &spec) {
  std::string why;
  const std::optional<Origin> o = cvc::net::parse_origin_spec(spec, &why);
  EXPECT_TRUE(o.has_value()) << spec << ": " << why;
  return o.value_or(Origin{});
}

// A fake transport: answers from a script, keyed on the URL, and records what it was sent.
class ScriptedClient : public cvc::net::HttpClient {
public:
  std::vector<std::pair<std::string, HttpResponse>> script;
  std::vector<HttpRequest> sent;
  HttpResponse send(const HttpRequest &req) override {
    sent.push_back(req);
    for (const auto &[url, r] : script)
      if (url == req.url) {
        HttpResponse out = r;
        out.canonical_url = req.url;
        return out;
      }
    HttpResponse r;
    r.ok = true;
    r.status = 404;
    r.canonical_url = req.url;
    return r;
  }
};

HttpResponse redirect(long status, const std::string &location) {
  HttpResponse r;
  r.ok = true;
  r.status = status;
  r.headers = {"Location: " + location};
  return r;
}

HttpResponse ok_body(const std::string &body) {
  HttpResponse r;
  r.ok = true;
  r.status = 200;
  r.body = body;
  return r;
}

bool has_header(const std::vector<std::string> &lines, const std::string &prefix) {
  for (const std::string &l : lines)
    if (l.rfind(prefix, 0) == 0)
      return true;
  return false;
}

// A fresh directory under the system temp dir, removed on scope-out.
struct TempDir {
  fs::path path;
  TempDir() {
    std::random_device rd;
    path =
        fs::temp_directory_path() / ("cvc-net-test-" + std::to_string(rd()) + std::to_string(rd()));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

std::string read_file(const fs::path &p) {
  std::ifstream in(p, std::ios::binary);
  std::ostringstream s;
  s << in.rdbuf();
  return s.str();
}

const std::string kToken = "eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiJ0ZXN0In0.c2lnbmF0dXJl";

} // namespace

// --- origins and the policy file ---------------------------------------------------------------

TEST(NetOrigin, ParsesSchemeHostAndPortWithDefaults) {
  const std::optional<Origin> a = cvc::net::parse_origin("HTTPS://TX.wtf/user/login?x=1#f");
  ASSERT_TRUE(a);
  EXPECT_EQ(a->scheme, "https");
  EXPECT_EQ(a->host, "tx.wtf");
  EXPECT_EQ(a->port, 443);
  EXPECT_EQ(a->str(), "https://tx.wtf");
  EXPECT_EQ(*cvc::net::parse_origin("https://tx.wtf:443"), *a) << "an explicit default port";
  const std::optional<Origin> b = cvc::net::parse_origin("http://127.0.0.1:8080");
  ASSERT_TRUE(b);
  EXPECT_EQ(b->port, 8080);
  EXPECT_EQ(b->str(), "http://127.0.0.1:8080");
  const std::optional<Origin> v6 = cvc::net::parse_origin("http://[::1]:9000/x");
  ASSERT_TRUE(v6);
  EXPECT_EQ(v6->host, "[::1]");
  EXPECT_NE(*cvc::net::parse_origin("http://tx.wtf"), *a) << "the scheme is part of the origin";
}

TEST(NetOrigin, RefusesWhatCouldBeReadTwoWays) {
  std::string why;
  for (const char *bad :
       {"ftp://tx.wtf/", "file:///etc/passwd", "tx.wtf", "https://user:pw@tx.wtf/",
        "https://allowed.example@evil.example/", "https://evil.example\\@allowed.example/",
        "https://tx.wtf /x", "https://tx.wtf:0/", "https://tx.wtf:70000/", "https://tx.wtf:8a/",
        "https:///x", "https://t_x.wtf/", "https://xn--bcher-kva.example\x01/", "https://[::1/"}) {
    why.clear();
    EXPECT_FALSE(cvc::net::parse_origin(bad, &why)) << bad;
    EXPECT_FALSE(why.empty()) << bad;
  }
  EXPECT_TRUE(cvc::net::parse_origin("https://xn--bcher-kva.example/")) << "punycode is fine";
}

TEST(NetOrigin, AnOriginSpecIsNotAUrl) {
  EXPECT_TRUE(cvc::net::parse_origin_spec("https://tx.wtf"));
  EXPECT_TRUE(cvc::net::parse_origin_spec("https://tx.wtf/")) << "a trailing slash is allowed";
  std::string why;
  EXPECT_FALSE(cvc::net::parse_origin_spec("https://tx.wtf/api", &why));
  EXPECT_NE(why.find("not an origin"), std::string::npos) << why;
}

TEST(NetPolicyFile, AllowAndCredentialLines) {
  NetPolicy p;
  std::string why;
  ASSERT_TRUE(cvc::net::parse_net_policy("# nicotina\n"
                                         "allow https://tx.wtf   # the API\n"
                                         "\n"
                                         "allow http://127.0.0.1:8080\n"
                                         "credential txwtf https://tx.wtf http://127.0.0.1:8080\n",
                                         p, &why))
      << why;
  ASSERT_EQ(p.allowed().size(), 2u);
  EXPECT_TRUE(p.allows_url("https://tx.wtf/user/login"));
  EXPECT_TRUE(p.allows_url("http://127.0.0.1:8080/x"));
  EXPECT_FALSE(p.allows_url("http://127.0.0.1:8081/x"));
  EXPECT_FALSE(p.allows_url("http://tx.wtf/"));
  ASSERT_EQ(p.credential_bindings().count("txwtf"), 1u);
  EXPECT_EQ(p.credential_bindings().at("txwtf").size(), 2u);

  why.clear();
  EXPECT_FALSE(p.allows_url("https://evil.example/", &why));
  EXPECT_NE(why.find("https://evil.example is not an origin this host allows"), std::string::npos)
      << why;
}

TEST(NetPolicyFile, ErrorsNameTheLine) {
  struct Case {
    const char *text, *expect;
  } cases[] = {
      {"allow https://tx.wtf\nalow https://x.example\n", "policy:2: unknown directive 'alow'"},
      {"allow\n", "policy:1: allow takes one origin"},
      {"allow https://a.example https://b.example\n", "policy:1: allow takes one origin"},
      {"credential txwtf\n", "policy:1: credential takes a name and at least one origin"},
      {"allow https://tx.wtf/api\n", "policy:1: 'https://tx.wtf/api' is a URL"},
  };
  for (const Case &c : cases) {
    NetPolicy p;
    std::string why;
    EXPECT_FALSE(cvc::net::parse_net_policy(c.text, p, &why, "policy")) << c.text;
    EXPECT_NE(why.find(c.expect), std::string::npos) << why;
  }
  NetPolicy p;
  std::string why;
  EXPECT_FALSE(cvc::net::load_net_policy_file("/nonexistent/net.policy", p, &why));
  EXPECT_NE(why.find("cannot read"), std::string::npos) << why;
}

// docs/ARIADNE.md 10.3: `user-links allowlist` keeps the links a user types (the shell's main
// window, ARIADNE_SHELL.md 4.14) to the allowlist; `user-links any`, the default, lets them go
// past it. Anything else is an error naming the line.
TEST(NetPolicyFile, UserLinksLine) {
  for (const char *text : {"user-links allowlist\n", "user-links any\n",
                           "allow https://tx.wtf\nuser-links allowlist # the page's own site\n"}) {
    NetPolicy p;
    std::string why;
    EXPECT_TRUE(cvc::net::parse_net_policy(text, p, &why, "policy")) << text << ": " << why;
  }
  struct Case {
    const char *text, *expect;
  } cases[] = {
      {"user-links\n", "policy:1: user-links takes allowlist or any"},
      {"allow https://tx.wtf\nuser-links sometimes\n",
       "policy:2: user-links takes allowlist or any"},
      {"user-links allowlist any\n", "policy:1: user-links takes allowlist or any"},
  };
  for (const Case &c : cases) {
    NetPolicy p;
    std::string why;
    EXPECT_FALSE(cvc::net::parse_net_policy(c.text, p, &why, "policy")) << c.text;
    EXPECT_NE(why.find(c.expect), std::string::npos) << why;
  }
}

// docs/roadmap/ARIADNE_SHELL_SH18b.md 8.3: `media-relay URL NAME` names the hub's relay and the
// credential its ticket request carries; the URL is kept ending in '/'.
TEST(NetPolicyFile, MediaRelayLine) {
  {
    NetPolicy p;
    std::string why;
    ASSERT_TRUE(cvc::net::parse_net_policy(
        "allow https://hub.example\nmedia-relay https://hub.example/media/ txwtf # the hub\n", p,
        &why, "policy"))
        << why;
    EXPECT_EQ(p.media_relay().url, "https://hub.example/media/");
    EXPECT_EQ(p.media_relay().credential, "txwtf");
  }
  {
    NetPolicy p;
    std::string why;
    ASSERT_TRUE(cvc::net::parse_net_policy("media-relay http://127.0.0.1:8411/media txwtf.hub\n", p,
                                           &why, "policy"))
        << why;
    EXPECT_EQ(p.media_relay().url, "http://127.0.0.1:8411/media/") << "kept ending in '/'";
  }
  EXPECT_TRUE(NetPolicy().media_relay().empty());
  struct Case {
    const char *text, *expect;
  } cases[] = {
      {"media-relay https://hub.example/media/\n",
       "policy:1: media-relay takes a URL and a credential name"},
      {"media-relay https://hub.example/media/ txwtf extra\n",
       "policy:1: media-relay takes a URL and a credential name"},
      {"media-relay ftp://hub.example/media/ txwtf\n", "policy:1: media-relay"},
      {"media-relay https://hub.example txwtf\n", "needs a path"},
      {"media-relay https://hub.example/media/?x=1 txwtf\n", "has a query"},
      {"media-relay https://hub.example/media/ tx/wtf\n", "is not a credential name"},
      {"media-relay https://a.example/media/ a\nmedia-relay https://b.example/media/ b\n",
       "policy:2: a second media-relay (one relay per host)"},
  };
  for (const Case &c : cases) {
    NetPolicy p;
    std::string why;
    EXPECT_FALSE(cvc::net::parse_net_policy(c.text, p, &why, "policy")) << c.text;
    EXPECT_NE(why.find(c.expect), std::string::npos) << c.text << ": " << why;
  }
}

TEST(NetPolicyFile, LoadsAFile) {
  TempDir dir;
  const fs::path file = dir.path / "net.policy";
  std::ofstream(file) << "allow https://tx.wtf\n";
  NetPolicy p;
  std::string why;
  ASSERT_TRUE(cvc::net::load_net_policy_file(file.string(), p, &why)) << why;
  EXPECT_TRUE(p.allows(origin("https://tx.wtf")));
}

// --- sockets' origins (the net-* verbs, ARIADNE_NET_ENGINE.md N5) ------------------------------

TEST(NetSocketOrigin, TcpAndTcpsAlwaysNameTheirPortAndHaveAWildcard) {
  const std::optional<Origin> a = cvc::net::parse_socket_url("TCP://Hub.Example:411");
  ASSERT_TRUE(a);
  EXPECT_EQ(a->scheme, "tcp");
  EXPECT_EQ(a->host, "hub.example");
  EXPECT_EQ(a->port, 411);
  EXPECT_TRUE(a->socket());
  EXPECT_EQ(a->str(), "tcp://hub.example:411");
  EXPECT_EQ(cvc::net::parse_socket_url("tcps://[::1]:4111/")->str(), "tcps://[::1]:4111");
  std::string why;
  for (const char *bad : {"tcp://hub.example", "tcp://hub.example/x", "tcp://*", "https://tx.wtf",
                          "tcp://user@hub.example:411", "udp://hub.example:411"}) {
    why.clear();
    EXPECT_FALSE(cvc::net::parse_socket_url(bad, &why)) << bad;
    EXPECT_FALSE(why.empty()) << bad;
  }
  EXPECT_NE((cvc::net::parse_socket_url("tcp://hub.example", &why), why).find("no port"),
            std::string::npos)
      << why;
  // An http(s) request never takes a socket's URL, nor a socket an http one.
  EXPECT_FALSE(cvc::net::parse_origin("tcp://hub.example:411"));
  EXPECT_FALSE(cvc::net::parse_socket_url("http://hub.example:411"));
  // In a policy: an origin, or a wildcard (with no port).
  const std::optional<Origin> any = cvc::net::parse_origin_spec("tcps://*");
  ASSERT_TRUE(any);
  EXPECT_TRUE(any->wildcard());
  EXPECT_EQ(any->str(), "tcps://*");
  EXPECT_FALSE(cvc::net::parse_origin_spec("tcp://*:411"));
  EXPECT_FALSE(cvc::net::parse_origin_spec("http://*")); // https://* is a wildcard; http has none
  EXPECT_FALSE(cvc::net::parse_origin_spec("tcp://hub.example"));
}

TEST(NetSocketOrigin, PublicAddressesAreTheGloballyRoutableOnes) {
  for (const char *pub : {"8.8.8.8", "1.1.1.1", "93.184.215.14", "2606:4700:4700::1111",
                          "[2001:4860:4860::8888]", "::ffff:8.8.8.8"})
    EXPECT_TRUE(cvc::net::public_address(pub)) << pub;
  for (const char *not_pub : {"0.0.0.0",
                              "127.0.0.1",
                              "127.8.9.10",
                              "10.0.0.1",
                              "172.16.0.1",
                              "172.31.255.255",
                              "192.168.1.5",
                              "100.64.0.1",
                              "100.127.255.254",
                              "169.254.169.254",
                              "169.254.1.1",
                              "192.0.2.7",
                              "198.51.100.7",
                              "203.0.113.7",
                              "198.18.0.1",
                              "224.0.0.251",
                              "255.255.255.255",
                              "240.0.0.1",
                              "::",
                              "::1",
                              "[::1]",
                              "fc00::1",
                              "fd00:ec2::254",
                              "fe80::1",
                              "ff02::1",
                              "2001:db8::1",
                              "::ffff:127.0.0.1",
                              "::ffff:10.1.2.3",
                              "64:ff9b::a00:1",
                              "not an address",
                              "",
                              "hub.example"})
    EXPECT_FALSE(cvc::net::public_address(not_pub)) << not_pub;
  // The edges of the private blocks.
  EXPECT_TRUE(cvc::net::public_address("172.15.255.255"));
  EXPECT_TRUE(cvc::net::public_address("172.32.0.0"));
  EXPECT_TRUE(cvc::net::public_address("100.63.255.255"));
  EXPECT_TRUE(cvc::net::public_address("100.128.0.0"));
  EXPECT_TRUE(cvc::net::public_address("11.0.0.0"));
}

TEST(NetSocketPolicy, AWildcardReachesPublicAddressesAndAPrivateOneOnlyByItsOwnLine) {
  NetPolicy p;
  std::string why;
  ASSERT_TRUE(cvc::net::parse_net_policy("allow tcp://*\n"
                                         "allow tcp://192.168.1.5:411\n"
                                         "allow tcp://hub.lan:411\n"
                                         "allow tcps://[::1]:4111\n",
                                         p, &why))
      << why;
  const auto sock = [](const char *url) { return *cvc::net::parse_socket_url(url); };
  // The wildcard: any name and port, but only to a public address.
  EXPECT_TRUE(p.allows_socket(sock("tcp://hub.example:411")));
  EXPECT_TRUE(p.allows_socket_address(sock("tcp://hub.example:411"), "93.184.215.14"));
  why.clear();
  EXPECT_FALSE(p.allows_socket_address(sock("tcp://hub.example:411"), "10.0.0.1", &why))
      << "a public name that resolves to a private address";
  EXPECT_NE(why.find("10.0.0.1 is not a public address"), std::string::npos) << why;
  EXPECT_NE(why.find("allow tcp://10.0.0.1:411"), std::string::npos) << why;
  EXPECT_FALSE(p.allows_socket_address(sock("tcp://127.0.0.1:411"), "127.0.0.1"))
      << "the wildcard never reaches loopback";
  EXPECT_FALSE(p.allows_socket_address(sock("tcp://10.0.0.1:411"), "10.0.0.1"));
  // A private address named by its own line, at that port only.
  EXPECT_TRUE(p.allows_socket_address(sock("tcp://192.168.1.5:411"), "192.168.1.5"));
  EXPECT_FALSE(p.allows_socket_address(sock("tcp://192.168.1.5:412"), "192.168.1.5"));
  // A line naming a host reaches what it resolves to only when that is public.
  EXPECT_TRUE(p.allows_socket_address(sock("tcp://hub.lan:411"), "93.184.215.14"));
  EXPECT_FALSE(p.allows_socket_address(sock("tcp://hub.lan:411"), "192.168.1.5"));
  // tcps has no wildcard here: only its own line, an IPv6 loopback named by it.
  EXPECT_FALSE(p.allows_socket(sock("tcps://hub.example:4111")));
  EXPECT_TRUE(p.allows_socket_address(sock("tcps://[::1]:4111"), "::1"));
  why.clear();
  EXPECT_FALSE(p.allows_socket_address(sock("tcps://[::1]:4112"), "::1", &why));
  EXPECT_NE(why.find("not an origin this host allows"), std::string::npos) << why;
  // A socket's wildcard is not an http origin, and an http line allows no socket.
  EXPECT_FALSE(p.allows_url("http://hub.example:411/"));
  NetPolicy http_only;
  ASSERT_TRUE(cvc::net::parse_net_policy("allow http://127.0.0.1:411\n", http_only, &why));
  EXPECT_FALSE(http_only.allows_socket(sock("tcp://127.0.0.1:411")));
  // Credentials and issuers stay on http(s) origins.
  NetPolicy bad;
  EXPECT_FALSE(cvc::net::parse_net_policy("credential hub tcp://hub.example:411\n", bad, &why));
  EXPECT_NE(why.find("http(s) origins"), std::string::npos) << why;
}

// --- https://*: any public https server (#1994) -------------------------------------------------

// A scripted transport that checks addresses as libcurl does: each request's address_refusal is
// asked about `addresses` (what the URL's host resolves to here), and a request none of them
// passes is not sent.
class CheckingClient : public ScriptedClient {
public:
  std::vector<std::string> addresses{"93.184.215.14"};
  bool checks_addresses() const override { return true; }
  HttpResponse send(const HttpRequest &req) override {
    if (req.address_refusal) {
      std::string why;
      for (const std::string &a : addresses)
        if ((why = req.address_refusal(a)).empty())
          return ScriptedClient::send(req);
      HttpResponse r;
      r.canonical_url = req.url;
      r.error = "cvc::net: refused: " + why;
      return r;
    }
    return ScriptedClient::send(req);
  }
};

TEST(NetHttpsWildcard, ParsesAndKeepsCredentialsAndIssuersOffIt) {
  const std::optional<Origin> any = cvc::net::parse_origin_spec("https://*");
  ASSERT_TRUE(any);
  EXPECT_TRUE(any->wildcard());
  EXPECT_EQ(any->str(), "https://*");
  std::string why;
  EXPECT_FALSE(cvc::net::parse_origin_spec("http://*", &why)) << "there is no http://*";
  EXPECT_FALSE(cvc::net::parse_origin_spec("https://*:8443"));
  EXPECT_FALSE(cvc::net::parse_origin("https://*/x")) << "a URL is never the wildcard";
  NetPolicy p;
  ASSERT_TRUE(cvc::net::parse_net_policy("allow https://*\n", p, &why)) << why;
  EXPECT_TRUE(p.allows_any_https());
  EXPECT_FALSE(p.allows_url("https://any.example/")) << "allows_url stays exact";
  NetPolicy bad;
  EXPECT_FALSE(
      cvc::net::parse_net_policy("allow https://*\ncredential tok https://*\n", bad, &why));
  EXPECT_NE(why.find("never bound to a wildcard"), std::string::npos) << why;
  EXPECT_FALSE(cvc::net::parse_net_policy("oidc https://id.example https://*\n", bad, &why));
  // A browser host warns of the line, which admits nothing there.
  EXPECT_NE(cvc::net::browser_policy_warning(p).find("no effect in a browser"), std::string::npos);
  EXPECT_EQ(cvc::net::browser_policy_warning(NetPolicy{}), "");
}

TEST(NetHttpsWildcard, AdmitsAnyHttpsOriginForPublicAddressesOnly) {
  NetPolicy p;
  std::string why;
  ASSERT_TRUE(cvc::net::parse_net_policy("allow https://*\n"
                                         "allow https://hub.lan\n"
                                         "allow https://192.168.1.5:8443\n",
                                         p, &why))
      << why;
  bool public_only = false;
  EXPECT_TRUE(p.allows_request("https://any.example/.well-known/x", &why, &public_only));
  EXPECT_TRUE(public_only) << "only the wildcard admits it";
  EXPECT_TRUE(p.allows_request("https://hub.lan/", &why, &public_only));
  EXPECT_FALSE(public_only) << "a line naming a host keeps today's reach";
  EXPECT_TRUE(p.allows_request("https://192.168.1.5:8443/", &why, &public_only));
  EXPECT_FALSE(public_only);
  why.clear();
  EXPECT_FALSE(p.allows_request("http://any.example/", &why)) << "no http://*";
  EXPECT_NE(why.find("not an origin this host allows"), std::string::npos) << why;

  const Origin any = origin("https://any.example");
  EXPECT_EQ(cvc::net::request_address_refusal(any, "93.184.215.14"), "");
  for (const char *priv : {"127.0.0.1", "10.0.0.1", "192.168.1.5", "169.254.169.254", "::1"})
    EXPECT_NE(cvc::net::request_address_refusal(any, priv).find("not a public address"),
              std::string::npos)
        << priv;
  EXPECT_NE(cvc::net::request_address_refusal(any, "10.0.0.1").find("allow https://10.0.0.1)"),
            std::string::npos)
      << cvc::net::request_address_refusal(any, "10.0.0.1");
  EXPECT_NE(cvc::net::request_address_refusal(origin("https://x.example:8443"), "::1")
                .find("allow https://[::1]:8443)"),
            std::string::npos);
}

TEST(NetHttpsWildcard, EachHopIsCheckedAndATransportThatCannotCheckIsRefused) {
  NetPolicy p;
  std::string why;
  ASSERT_TRUE(
      cvc::net::parse_net_policy("allow https://*\nallow https://named.example\n", p, &why));
  CheckingClient c;
  c.script = {{"https://named.example/a", redirect(302, "https://wild.example/b")},
              {"https://wild.example/b", ok_body("found")}};
  HttpRequest req;
  req.url = "https://named.example/a";
  HttpResponse r = cvc::net::send(c, req, p);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.body, "found");
  ASSERT_EQ(c.sent.size(), 2u);
  EXPECT_FALSE(c.sent[0].address_refusal) << "the named origin's request has no address check";
  EXPECT_TRUE(c.sent[1].address_refusal) << "the hop the wildcard admits has one";

  // The same hop to a name that resolves to a private address is refused there.
  c.sent.clear();
  c.addresses = {"10.0.0.1"};
  r = cvc::net::send(c, req, p);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("not a public address"), std::string::npos) << r.error;
  EXPECT_EQ(c.sent.size(), 1u) << "the first went; the hop was refused at its addresses";

  // A transport that does not check addresses gets no wildcard request at all.
  ScriptedClient blind;
  req.url = "https://wild.example/b";
  r = cvc::net::send(blind, req, p);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("cannot honour"), std::string::npos) << r.error;
  EXPECT_TRUE(blind.sent.empty());
}

#if CVC_NET_POLICY_HAVE_TLS
// Through libcurl, against https servers on loopback: their names and addresses are private, so
// only lines naming 127.0.0.1 reach them, never the wildcard, at the first request or at a hop.
TEST(NetHttpsWildcard, LibcurlRefusesAPrivateAddressBeforeConnecting) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "libcvc built without an HTTP backend";
  const cvc_test::TlsIdentity id = cvc_test::make_localhost_identity();
  cvc_test::LocalHttpsServer target(id,
                                    [](const LocalHttpServer::Request &) -> LocalHttpServer::Reply {
                                      return {200, {}, "hello"};
                                    });
  const std::string target_by_name = target.url("/x"); // https://localhost:PORT/x
  const std::string target_by_address = "https://127.0.0.1:" + std::to_string(target.port()) + "/x";
  cvc_test::LocalHttpsServer hop(id, [&](const LocalHttpServer::Request &) {
    return LocalHttpServer::Reply{302, {"Location: " + target_by_name}, ""};
  });
  std::string err;
  cvc::net::HttpClientOptions opts;
  opts.ca_pem = id.ca_pem;
  std::unique_ptr<cvc::net::HttpClient> client = cvc::net::make_http_client(opts, &err);
  if (!client)
    GTEST_SKIP() << err;
  if (!client->checks_addresses())
    GTEST_SKIP() << "this build's transport checks no addresses (the browser's)";
  NetPolicy p;
  ASSERT_TRUE(cvc::net::parse_net_policy(
      "allow https://*\nallow https://127.0.0.1:" + std::to_string(hop.port()) + "\n", p, &err))
      << err;
  HttpRequest req;
  for (const std::string &url :
       {target_by_name, target_by_address,
        std::string("https://10.0.0.1:" + std::to_string(target.port())) + "/x"}) {
    req.url = url;
    const HttpResponse r = cvc::net::send(*client, req, p);
    EXPECT_FALSE(r.ok) << url;
    EXPECT_EQ(r.status, 0) << url;
    EXPECT_NE(r.error.find("not a public address"), std::string::npos) << url << ": " << r.error;
  }
  EXPECT_TRUE(target.requests().empty()) << "nothing reached the server";

  // A private address its own line names is reached; its redirect to a name the wildcard alone
  // admits is refused at the hop.
  req.url = "https://127.0.0.1:" + std::to_string(hop.port()) + "/start";
  HttpResponse r = cvc::net::send(*client, req, p);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("https://localhost:" + std::to_string(target.port()) + " resolved to"),
            std::string::npos)
      << r.error;
  EXPECT_NE(r.error.find("not a public address"), std::string::npos) << r.error;
  EXPECT_EQ(hop.requests().size(), 1u);
  EXPECT_TRUE(target.requests().empty());

  // And the target by its own address's line: reached.
  NetPolicy named;
  ASSERT_TRUE(cvc::net::parse_net_policy(
      "allow https://127.0.0.1:" + std::to_string(target.port()) + "\n", named, &err));
  req.url = target_by_address;
  r = cvc::net::send(*client, req, named);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(r.body, "hello");
}
#endif

TEST(NetPolicy, DefaultAllowsNothing) {
  NetPolicy p;
  EXPECT_FALSE(p.allows_url("https://tx.wtf/"));
  EXPECT_FALSE(p.allows_url("http://127.0.0.1/"));
}

// --- send(req, policy) -------------------------------------------------------------------------

TEST(NetCheckedSend, RefusedOriginIsNeverDispatched) {
  cvc::app app;
  auto *fake = new ScriptedClient;
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  NetPolicy p;
  p.allow(origin("https://tx.wtf"));
  HttpRequest req;
  req.url = "https://evil.example/steal";
  const HttpResponse r = cvc::net::send(app, req, p);
  EXPECT_FALSE(r.ok);
  EXPECT_EQ(r.status, 0);
  EXPECT_NE(r.error.find("refused"), std::string::npos) << r.error;
  EXPECT_NE(r.error.find("https://evil.example"), std::string::npos) << r.error;
  EXPECT_TRUE(fake->sent.empty());

  req.url = "https://tx.wtf/ok";
  fake->script = {{"https://tx.wtf/ok", ok_body("fine")}};
  const HttpResponse ok = cvc::net::send(app, req, p);
  EXPECT_TRUE(ok.ok);
  EXPECT_EQ(ok.body, "fine");
  ASSERT_EQ(fake->sent.size(), 1u);
  EXPECT_FALSE(fake->sent[0].follow_redirects) << "the transport never follows on its own";
}

TEST(NetCheckedSend, RedirectsAreCheckedHopByHop) {
  cvc::app app;
  auto *fake = new ScriptedClient;
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  NetPolicy p;
  p.allow(origin("https://tx.wtf"));
  p.allow(origin("https://media.tx.wtf"));
  fake->script = {
      {"https://tx.wtf/a", redirect(302, "/b")},                         // same origin
      {"https://tx.wtf/b", redirect(301, "https://media.tx.wtf/c?x=1")}, // allowed origin
      {"https://media.tx.wtf/c?x=1", ok_body("arrived")},
      {"https://tx.wtf/out", redirect(302, "https://evil.example/")}, // not allowed
      {"https://tx.wtf/rel/x", redirect(307, "y")},                   // relative path
      {"https://tx.wtf/rel/y", ok_body("relative")},
      {"https://tx.wtf/loop", redirect(302, "/loop")},
  };
  HttpRequest req;
  req.url = "https://tx.wtf/a";
  req.headers = {"Authorization: Bearer secret-for-tx", "X-Keep: 1"};
  HttpResponse r = cvc::net::send(app, req, p);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.body, "arrived");
  ASSERT_EQ(fake->sent.size(), 3u);
  EXPECT_TRUE(has_header(fake->sent[1].headers, "Authorization:")) << "same origin keeps it";
  EXPECT_FALSE(has_header(fake->sent[2].headers, "Authorization:")) << "another origin drops it";
  EXPECT_TRUE(has_header(fake->sent[2].headers, "X-Keep:"));

  fake->sent.clear();
  req.url = "https://tx.wtf/out";
  r = cvc::net::send(app, req, p);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("https://evil.example is not an origin this host allows"),
            std::string::npos)
      << r.error;
  EXPECT_EQ(fake->sent.size(), 1u) << "the disallowed hop is never requested";

  req.url = "https://tx.wtf/rel/x";
  r = cvc::net::send(app, req, p);
  EXPECT_EQ(r.body, "relative");

  req.url = "https://tx.wtf/loop";
  req.max_redirects = 3;
  r = cvc::net::send(app, req, p);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find("more than 3 redirects"), std::string::npos) << r.error;

  fake->sent.clear();
  req.url = "https://tx.wtf/out";
  req.follow_redirects = false; // the caller does not follow: the 3xx itself is the reply
  r = cvc::net::send(app, req, p);
  EXPECT_TRUE(r.ok);
  EXPECT_EQ(r.status, 302);
  EXPECT_EQ(fake->sent.size(), 1u);
}

TEST(NetCheckedSend, SeeOtherAndPostRedirectsBecomeBodylessGets) {
  cvc::app app;
  auto *fake = new ScriptedClient;
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  NetPolicy p;
  p.allow(origin("https://tx.wtf"));
  fake->script = {{"https://tx.wtf/form", redirect(303, "/done")},
                  {"https://tx.wtf/keep", redirect(307, "/done")},
                  {"https://tx.wtf/done", ok_body("done")}};
  HttpRequest req;
  req.url = "https://tx.wtf/form";
  req.method = "POST";
  req.body = "a=1";
  req.headers = {"Content-Type: application/x-www-form-urlencoded"};
  ASSERT_TRUE(cvc::net::send(app, req, p).ok);
  ASSERT_EQ(fake->sent.size(), 2u);
  EXPECT_EQ(fake->sent[1].method, "GET");
  EXPECT_TRUE(fake->sent[1].body.empty());
  EXPECT_FALSE(has_header(fake->sent[1].headers, "Content-Type:"));

  fake->sent.clear();
  req.url = "https://tx.wtf/keep";
  ASSERT_TRUE(cvc::net::send(app, req, p).ok);
  ASSERT_EQ(fake->sent.size(), 2u);
  EXPECT_EQ(fake->sent[1].method, "POST") << "307 keeps the method";
  EXPECT_EQ(fake->sent[1].body, "a=1");
}

// End to end over the real backend: server A redirects to server B, another origin (another
// port). Allowed, the redirect is followed; not allowed, B never sees a request.
TEST(NetCheckedSend, LocalServersRedirectAcrossOrigins) {
  if (!cvc::net::have_http_backend())
    GTEST_SKIP() << "built without an HTTP backend";
  cvc::app app;
  LocalHttpServer b([](const LocalHttpServer::Request &) {
    return LocalHttpServer::Reply{200, {"Content-Type: text/plain"}, "from-b"};
  });
  const std::string to_b = b.url("/landing");
  LocalHttpServer a([&](const LocalHttpServer::Request &req) {
    if (req.target == "/go")
      return LocalHttpServer::Reply{302, {"Location: " + to_b}, ""};
    return LocalHttpServer::Reply{200, {}, "from-a"};
  });
  HttpRequest req;
  req.url = a.url("/go");
  req.headers = {"Authorization: Bearer for-a-only"};

  NetPolicy only_a;
  only_a.allow(origin(a.origin()));
  HttpResponse r = cvc::net::send(app, req, only_a);
  EXPECT_FALSE(r.ok);
  EXPECT_NE(r.error.find(b.origin() + " is not an origin this host allows"), std::string::npos)
      << r.error;
  EXPECT_TRUE(b.requests().empty()) << "the refused hop must not be requested";

  NetPolicy both = only_a;
  both.allow(origin(b.origin()));
  r = cvc::net::send(app, req, both);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_EQ(r.status, 200);
  EXPECT_EQ(r.body, "from-b");
  EXPECT_EQ(cvc::net::response_header(r.headers, "content-type"), "text/plain");
  ASSERT_EQ(b.requests().size(), 1u);
  EXPECT_EQ(b.requests()[0].header("Authorization"), "") << "dropped on the cross-origin hop";
  ASSERT_EQ(a.requests().size(), 2u);
  EXPECT_EQ(a.requests()[0].header("Authorization"), "Bearer for-a-only");

  NetPolicy none;
  req.url = a.url("/plain");
  EXPECT_FALSE(cvc::net::send(app, req, none).ok);
  EXPECT_EQ(a.requests().size(), 2u) << "a default policy reaches nothing";
}

// --- start(req[, policy]): the same without blocking -------------------------------------------

namespace {

// A transport that answers later, as the browser's fetch does in a build without threads: start()
// queues the request, and answer() replies to the oldest one from the script, as the page's event
// loop would.
class DeferredClient : public ScriptedClient {
public:
  struct Transfer : cvc::net::HttpTransfer {
    bool aborted = false;
    void abort() override { aborted = true; }
  };
  struct Pending {
    HttpRequest req;
    cvc::net::HttpDone done;
    std::shared_ptr<Transfer> transfer;
  };
  std::vector<Pending> pending;

  bool starts_async() const override { return true; }
  std::shared_ptr<cvc::net::HttpTransfer> start(const HttpRequest &req,
                                                cvc::net::HttpDone done) override {
    auto t = std::make_shared<Transfer>();
    pending.push_back({req, std::move(done), t});
    return t;
  }
  // Answer the oldest request still wanted (an aborted one is dropped unanswered). False: none.
  bool answer() {
    while (!pending.empty()) {
      Pending p = std::move(pending.front());
      pending.erase(pending.begin());
      if (p.transfer->aborted)
        continue;
      p.done(send(p.req));
      return true;
    }
    return false;
  }
};

} // namespace

TEST(NetStart, ABlockingTransportAnswersBeforeStartReturns) {
  cvc::app app;
  auto *fake = new ScriptedClient;
  fake->script = {{"https://tx.wtf/a", ok_body("now")}};
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  EXPECT_FALSE(cvc::net::http_starts_async(app));
  HttpRequest req;
  req.url = "https://tx.wtf/a";
  std::optional<HttpResponse> got;
  const auto t = cvc::net::start(app, req, [&](HttpResponse r) { got = std::move(r); });
  EXPECT_EQ(t, nullptr);
  ASSERT_TRUE(got);
  EXPECT_EQ(got->body, "now");

  // An invalid method is refused as send() refuses it, before anything is sent.
  got.reset();
  req.method = "NOT A VERB";
  EXPECT_EQ(cvc::net::start(app, req, [&](HttpResponse r) { got = std::move(r); }), nullptr);
  ASSERT_TRUE(got);
  EXPECT_FALSE(got->ok);
  EXPECT_EQ(fake->sent.size(), 1u);
}

TEST(NetStart, AnAsyncTransportAnswersLater) {
  cvc::app app;
  auto *fake = new DeferredClient;
  fake->script = {{"https://tx.wtf/a", ok_body("later")}};
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  EXPECT_TRUE(cvc::net::http_starts_async(app));
  HttpRequest req;
  req.url = "https://tx.wtf/a";
  req.method = ""; // normalized to GET before the transport sees it
  std::optional<HttpResponse> got;
  const auto t = cvc::net::start(app, req, [&](HttpResponse r) { got = std::move(r); });
  ASSERT_NE(t, nullptr);
  EXPECT_FALSE(got) << "no reply until the transport answers";
  ASSERT_EQ(fake->pending.size(), 1u);
  EXPECT_EQ(fake->pending[0].req.method, "GET");
  ASSERT_TRUE(fake->answer());
  ASSERT_TRUE(got);
  EXPECT_EQ(got->body, "later");
}

TEST(NetStart, ThePolicyIsCheckedHopByHop) {
  cvc::app app;
  auto *fake = new DeferredClient;
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  auto p = std::make_shared<NetPolicy>();
  p->allow(origin("https://tx.wtf"));
  p->allow(origin("https://media.tx.wtf"));
  fake->script = {
      {"https://tx.wtf/a", redirect(302, "/b")},
      {"https://tx.wtf/b", redirect(301, "https://media.tx.wtf/c")},
      {"https://media.tx.wtf/c", ok_body("arrived")},
      {"https://tx.wtf/out", redirect(302, "https://evil.example/")},
  };
  HttpRequest req;
  req.url = "https://tx.wtf/a";
  req.headers = {"Authorization: Bearer secret-for-tx"};
  std::optional<HttpResponse> got;
  const auto done = [&](HttpResponse r) { got = std::move(r); };
  ASSERT_NE(cvc::net::start(app, req, p, done), nullptr);
  int hops = 0;
  while (!got && fake->answer())
    ++hops;
  EXPECT_EQ(hops, 3) << "each hop is started from the last one's reply";
  ASSERT_TRUE(got && got->ok) << (got ? got->error : "no reply");
  EXPECT_EQ(got->body, "arrived");
  ASSERT_EQ(fake->sent.size(), 3u);
  EXPECT_FALSE(fake->sent[0].follow_redirects) << "the transport never follows on its own";
  EXPECT_TRUE(has_header(fake->sent[1].headers, "Authorization:"));
  EXPECT_FALSE(has_header(fake->sent[2].headers, "Authorization:")) << "another origin drops it";

  // A refused origin is answered in place, never dispatched; a refused hop ends the request.
  got.reset();
  fake->sent.clear();
  req.url = "https://evil.example/steal";
  EXPECT_EQ(cvc::net::start(app, req, p, done), nullptr);
  ASSERT_TRUE(got);
  EXPECT_NE(got->error.find("refused"), std::string::npos) << got->error;
  EXPECT_TRUE(fake->pending.empty());
  got.reset();
  req.url = "https://tx.wtf/out";
  cvc::net::start(app, req, p, done);
  while (!got && fake->answer()) {
  }
  ASSERT_TRUE(got);
  EXPECT_NE(got->error.find("https://evil.example is not an origin this host allows"),
            std::string::npos)
      << got->error;
  EXPECT_EQ(fake->sent.size(), 1u) << "the disallowed hop is never requested";
}

TEST(NetStart, AbortEndsTheHopInFlightAndNothingAnswers) {
  cvc::app app;
  auto *fake = new DeferredClient;
  cvc::net::set_http_client(app, std::unique_ptr<cvc::net::HttpClient>(fake));
  auto p = std::make_shared<NetPolicy>();
  p->allow(origin("https://tx.wtf"));
  fake->script = {{"https://tx.wtf/a", redirect(302, "/b")}, {"https://tx.wtf/b", ok_body("b")}};
  HttpRequest req;
  req.url = "https://tx.wtf/a";
  bool called = false;
  auto captured = std::make_shared<int>(0); // what the callback holds goes with abort()
  std::weak_ptr<int> watch = captured;
  const auto t = cvc::net::start(app, req, p, [&called, captured](HttpResponse) { called = true; });
  captured.reset();
  ASSERT_NE(t, nullptr);
  ASSERT_TRUE(fake->answer()); // the redirect: the second hop is in flight
  ASSERT_EQ(fake->pending.size(), 1u);
  t->abort();
  EXPECT_TRUE(fake->pending[0].transfer->aborted) << "the hop in flight is aborted";
  EXPECT_TRUE(watch.expired());
  EXPECT_FALSE(fake->answer());
  EXPECT_FALSE(called);
  t->abort(); // idempotent
}

// --- the credential store ----------------------------------------------------------------------

TEST(NetCredentials, AnUnboundCredentialGoesOnlyWhereItCameFrom) {
  CredentialStore store;
  const Origin tx = origin("https://tx.wtf"), other = origin("https://other.example");
  std::string why;
  ASSERT_TRUE(store.capture("txwtf", tx, kToken, &why)) << why;
  EXPECT_TRUE(why.empty());
  EXPECT_EQ(store.token_for("txwtf", tx), kToken);
  EXPECT_FALSE(store.token_for("txwtf", other));
  EXPECT_FALSE(store.token_for("nope", tx));
  EXPECT_TRUE(store.has("txwtf"));
  EXPECT_TRUE(store.has("txwtf", tx));
  EXPECT_FALSE(store.has("txwtf", other));
  // The same name from another origin is its own credential, bound there.
  const std::string other_token = "b3RoZXItb3JpZ2luLXRva2Vu";
  ASSERT_TRUE(store.capture("txwtf", other, other_token));
  EXPECT_EQ(store.token_for("txwtf", tx), kToken);
  EXPECT_EQ(store.token_for("txwtf", other), other_token);
  EXPECT_EQ(store.names(), (std::vector<std::string>{"txwtf"}));
}

TEST(NetCredentials, ABoundCredentialGoesToItsOriginsOnly) {
  CredentialStore store;
  const Origin tx = origin("https://tx.wtf"), api = origin("https://api.tx.wtf"),
               evil = origin("https://evil.example");
  store.bind("txwtf", {tx, api});
  std::string why;
  EXPECT_FALSE(store.capture("txwtf", evil, kToken, &why));
  EXPECT_NE(why.find("not bound to https://evil.example"), std::string::npos) << why;
  EXPECT_EQ(why.find(kToken), std::string::npos) << "an error never quotes the token";
  EXPECT_FALSE(store.has("txwtf"));

  ASSERT_TRUE(store.capture("txwtf", tx, kToken));
  EXPECT_EQ(store.token_for("txwtf", tx), kToken);
  EXPECT_EQ(store.token_for("txwtf", api), kToken) << "bound to both";
  EXPECT_FALSE(store.token_for("txwtf", evil));
  // A new capture from another bound origin replaces it: a bound name holds one token.
  const std::string next = "bmV4dC10b2tlbi1mcm9tLWFwaQ";
  ASSERT_TRUE(store.capture("txwtf", api, next));
  EXPECT_EQ(store.token_for("txwtf", tx), next);
}

TEST(NetCredentials, RefusesMalformedNamesAndTokens) {
  CredentialStore store;
  const Origin tx = origin("https://tx.wtf");
  std::string why;
  EXPECT_FALSE(store.capture("bad name", tx, kToken, &why));
  EXPECT_FALSE(store.capture("", tx, kToken, &why));
  EXPECT_FALSE(store.capture(std::string(65, 'a'), tx, kToken, &why));
  for (const std::string &bad :
       {std::string("short"), kToken + "\r\nX-Injected: 1", std::string("has space in it ok"),
        std::string(5000, 'a'), std::string("=================")}) {
    why.clear();
    EXPECT_FALSE(store.capture("txwtf", tx, bad, &why)) << bad;
    EXPECT_EQ(why.find(bad), std::string::npos) << "the error must not quote it";
  }
  EXPECT_TRUE(CredentialStore::valid_token("YWJjZGVmZ2hpamtsbW5vcA=="));
  EXPECT_TRUE(CredentialStore::valid_token(kToken));
  EXPECT_FALSE(store.has("txwtf"));
}

TEST(NetCredentials, ForgetAndClear) {
  CredentialStore store;
  const Origin tx = origin("https://tx.wtf");
  ASSERT_TRUE(store.capture("txwtf", tx, kToken));
  ASSERT_TRUE(store.capture("other", tx, "YW5vdGhlci10b2tlbi12YWx1ZQ"));
  EXPECT_TRUE(store.forget("txwtf"));
  EXPECT_FALSE(store.forget("txwtf")) << "nothing left to forget";
  EXPECT_FALSE(store.token_for("txwtf", tx));
  EXPECT_TRUE(store.has("other"));
  store.clear();
  EXPECT_TRUE(store.names().empty());
}

TEST(NetCredentials, PersistsOwnerOnlyAndRoundTrips) {
  TempDir dir;
  const fs::path file = dir.path / "cvc" / "credentials" / "nicotina";
  const Origin tx = origin("https://tx.wtf");
  {
    CredentialStore store(file.string());
    ASSERT_TRUE(store.load()) << "a missing file holds nothing";
    std::string why;
    ASSERT_TRUE(store.capture("txwtf", tx, kToken, &why)) << why;
    EXPECT_TRUE(why.empty()) << why;
  }
  ASSERT_TRUE(fs::exists(file));
  const std::string text = read_file(file);
  EXPECT_NE(text.find("txwtf https://tx.wtf " + kToken + "\n"), std::string::npos) << text;
#if !defined(_WIN32)
  struct stat st {};
  ASSERT_EQ(::stat(file.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600u);
  ASSERT_EQ(::stat(file.parent_path().c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0700u) << "the directory it made is the user's alone";
#endif
  {
    CredentialStore again(file.string());
    std::string why;
    ASSERT_TRUE(again.load(&why)) << why;
    EXPECT_EQ(again.token_for("txwtf", tx), kToken);
    EXPECT_TRUE(again.forget("txwtf", &why)) << why;
  }
  EXPECT_EQ(read_file(file).find(kToken), std::string::npos) << "forget rewrites the file";
  CredentialStore empty(file.string());
  ASSERT_TRUE(empty.load());
  EXPECT_FALSE(empty.has("txwtf"));
}

// A store that does not sync (a test's temporary file) writes the same file, owner-only, and the
// next store reads it back. A store syncs unless it is told not to.
TEST(NetCredentials, AStoreThatDoesNotSyncWritesTheSameFile) {
  TempDir dir;
  const fs::path file = dir.path / "unsynced" / "credentials";
  const Origin tx = origin("https://tx.wtf");
  EXPECT_TRUE(CredentialStore().syncs());
  EXPECT_TRUE(CredentialStore(file.string()).syncs());
  {
    CredentialStore store(file.string(), /*sync=*/false);
    EXPECT_FALSE(store.syncs());
    std::string why;
    ASSERT_TRUE(store.capture("txwtf", tx, kToken, &why)) << why;
    EXPECT_TRUE(why.empty()) << why;
    EXPECT_FALSE(store.for_principal("file:/home/joe")->syncs()) << "every view of it";
  }
  const std::string text = read_file(file);
  EXPECT_NE(text.find("txwtf https://tx.wtf " + kToken + "\n"), std::string::npos) << text;
#if !defined(_WIN32)
  struct stat st {};
  ASSERT_EQ(::stat(file.c_str(), &st), 0);
  EXPECT_EQ(st.st_mode & 0777, 0600u);
#endif
  std::size_t files = 0;
  for (const fs::directory_entry &e : fs::directory_iterator(file.parent_path()))
    files += e.is_regular_file() ? 1 : 0;
  EXPECT_EQ(files, 1u) << "no temporary file left beside it";
  CredentialStore again(file.string());
  std::string why;
  ASSERT_TRUE(again.load(&why)) << why;
  EXPECT_EQ(again.token_for("txwtf", tx), kToken);
}

// --credential-env's tokens: bound names only, ahead of the file's token for the run, never
// written, and replaced by a capture.
TEST(NetCredentials, AProvidedTokenIsHeldForTheRunAndNeverWritten) {
  TempDir dir;
  const fs::path file = dir.path / "creds";
  const Origin api = origin("https://api.example"), other = origin("https://other.example");
  const std::string from_file = "ZnJvbS10aGUtZmlsZS10b2tlbg";
  const std::string from_env = "Y3Z0b2tfZnJvbS10aGUtZW52aXJvbm1lbnQ";
  {
    CredentialStore store(file.string());
    store.bind("cvcpkg", {api});
    ASSERT_TRUE(store.capture("cvcpkg", api, from_file));
  }
  CredentialStore store(file.string());
  std::string why;
  EXPECT_FALSE(store.provide("unbound", from_env, &why));
  EXPECT_NE(why.find("bound to no origin"), std::string::npos) << why;
  store.bind("cvcpkg", {api});
  ASSERT_TRUE(store.load(&why)) << why;
  EXPECT_FALSE(store.provide("cvcpkg", "short", &why));
  EXPECT_EQ(why.find("short"), std::string::npos) << "the error must not quote it";
  ASSERT_TRUE(store.provide("cvcpkg", from_env, &why)) << why;
  EXPECT_EQ(store.token_for("cvcpkg", api), from_env) << "ahead of the file's";
  EXPECT_FALSE(store.token_for("cvcpkg", other));

  // Another credential's capture rewrites the file: the file's token stays, the provided one is
  // not written.
  ASSERT_TRUE(store.capture("misc", other, "bWlzYy1jYXB0dXJlZC10b2tlbg"));
  std::string text = read_file(file);
  EXPECT_NE(text.find(from_file), std::string::npos) << text;
  EXPECT_EQ(text.find(from_env), std::string::npos) << text;

  // A capture of the name replaces both; forget drops it.
  const std::string captured = "Y2FwdHVyZWQtYWZ0ZXItdGhlLWVudg";
  ASSERT_TRUE(store.capture("cvcpkg", api, captured));
  EXPECT_EQ(store.token_for("cvcpkg", api), captured);
  text = read_file(file);
  EXPECT_NE(text.find(captured), std::string::npos);
  EXPECT_EQ(text.find(from_file), std::string::npos);
  EXPECT_TRUE(store.forget("cvcpkg"));
  EXPECT_FALSE(store.has("cvcpkg"));
}

#if !defined(_WIN32)
TEST(NetCredentials, RefusesAFileOthersCanRead) {
  TempDir dir;
  const fs::path file = dir.path / "creds";
  std::ofstream(file) << "txwtf https://tx.wtf " << kToken << "\n";
  ::chmod(file.c_str(), 0644);
  CredentialStore store(file.string());
  std::string why;
  EXPECT_FALSE(store.load(&why));
  EXPECT_NE(why.find("open to other users"), std::string::npos) << why;
  EXPECT_FALSE(store.has("txwtf"));
  ::chmod(file.c_str(), 0600);
  EXPECT_TRUE(store.load(&why)) << why;
  EXPECT_TRUE(store.has("txwtf"));
}
#endif

TEST(NetCredentials, AMalformedFileIsRefusedWithoutQuotingIt) {
  TempDir dir;
  const fs::path file = dir.path / "creds";
  {
    std::ofstream out(file);
    out << "# header\ntxwtf https://tx.wtf " << kToken << " trailing\n";
  }
  fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
  CredentialStore store(file.string());
  std::string why;
  EXPECT_FALSE(store.load(&why));
  EXPECT_NE(why.find("line 2"), std::string::npos) << why;
  EXPECT_EQ(why.find(kToken), std::string::npos) << why;
}

TEST(NetCredentials, AStoreNameLivesInTheConfigDir) {
#if defined(_WIN32)
  GTEST_SKIP() << "the POSIX config dir";
#else
  const char *old = std::getenv("XDG_CONFIG_HOME");
  const std::string saved = old ? old : "";
  ::setenv("XDG_CONFIG_HOME", "/tmp/xdg-test", 1);
  EXPECT_EQ(CredentialStore::resolve_path("nicotina"), "/tmp/xdg-test/cvc/credentials/nicotina");
  EXPECT_EQ(CredentialStore::resolve_path("./nicotina"), "./nicotina") << "a path is a path";
  EXPECT_EQ(CredentialStore::resolve_path("/var/x/creds"), "/var/x/creds");
  if (old)
    ::setenv("XDG_CONFIG_HOME", saved.c_str(), 1);
  else
    ::unsetenv("XDG_CONFIG_HOME");
#endif
}

// --- credentials per principal (docs/roadmap/ARIADNE_SHELL.md 4.12) ----------------------------

TEST(NetCredentialPrincipals, ACredentialIsFoundOnlyByItsPrincipal) {
  CredentialStore store;
  const Origin tx = origin("https://tx.wtf"), apps = origin("https://apps.example.org");
  EXPECT_EQ(store.principal(), "local");
  const std::shared_ptr<CredentialStore> remote =
      store.for_principal("remote:https://apps.example.org");
  ASSERT_TRUE(remote);
  EXPECT_EQ(remote->principal(), "remote:https://apps.example.org");
  ASSERT_TRUE(store.capture("txwtf", tx, kToken));
  // A stranger names the reader's credential: nothing, for any origin.
  EXPECT_FALSE(remote->has("txwtf"));
  EXPECT_FALSE(remote->token_for("txwtf", tx));
  EXPECT_TRUE(remote->names().empty());
  // Its own, of the same name, from its own origin: the reader's is untouched.
  const std::string mine = "cmVtb3RlLXByaW5jaXBhbHMtdG9rZW4";
  ASSERT_TRUE(remote->capture("txwtf", apps, mine));
  EXPECT_EQ(remote->token_for("txwtf", apps), mine);
  EXPECT_EQ(store.token_for("txwtf", tx), kToken);
  EXPECT_FALSE(store.token_for("txwtf", apps)) << "the reader's view finds none of the stranger's";
  // Two views of one principal see the same; its spelling does not matter.
  const std::shared_ptr<CredentialStore> again =
      store.for_principal("remote:HTTPS://Apps.Example.org:443/");
  ASSERT_TRUE(again);
  EXPECT_TRUE(again->same_view(*remote));
  EXPECT_FALSE(again->same_view(store));
  EXPECT_EQ(again->token_for("txwtf", apps), mine);
  // clear and forget are a principal's own.
  remote->clear();
  EXPECT_FALSE(remote->has("txwtf"));
  EXPECT_EQ(store.token_for("txwtf", tx), kToken);
  ASSERT_TRUE(remote->capture("txwtf", apps, mine));
  EXPECT_TRUE(store.forget("txwtf"));
  EXPECT_TRUE(remote->has("txwtf"));
  // A store of its own (another file) shares nothing with this one.
  CredentialStore other;
  EXPECT_FALSE(other.for_principal("remote:https://apps.example.org")->has("txwtf"));
}

TEST(NetCredentialPrincipals, BindingsAndRenewersAreAPrincipalsOwn) {
  CredentialStore store;
  const Origin tx = origin("https://tx.wtf"), apps = origin("https://apps.example.org");
  store.bind("txwtf", {tx}); // the launcher's policy binds its own names
  const std::shared_ptr<CredentialStore> remote =
      store.for_principal("remote:https://apps.example.org");
  EXPECT_TRUE(remote->binding("txwtf").empty());
  std::string why;
  EXPECT_TRUE(remote->capture("txwtf", apps, kToken, &why)) << why;
  EXPECT_FALSE(store.capture("txwtf", apps, kToken, &why)) << "the reader's is bound to tx.wtf";
  struct Renewer : cvc::net::CredentialRenewer {
    bool expiring() const override { return false; }
    using cvc::net::CredentialRenewer::renew;
    std::string renew(const std::string &, const std::function<bool()> &) override { return ""; }
  };
  const auto r = std::make_shared<Renewer>();
  store.set_renewer("txwtf", r);
  EXPECT_EQ(store.renewer("txwtf"), r);
  EXPECT_EQ(remote->renewer("txwtf"), nullptr);
  remote->clear();
  EXPECT_EQ(store.renewer("txwtf"), r) << "its clear drops its own renewers only";
}

TEST(NetCredentialPrincipals, PrincipalsAsWritten) {
  for (const char *p : {"local", "file:/home/joe/apps", "file:C:/Users/Joe Q/apps",
                        "remote:https://apps.example.org", "remote:http://127.0.0.1:8080"})
    EXPECT_TRUE(CredentialStore::valid_principal(p)) << p;
  EXPECT_EQ(CredentialStore::canonical_principal("remote:HTTPS://Apps.Example.org:443/"),
            "remote:https://apps.example.org");
  EXPECT_EQ(CredentialStore::canonical_principal("file:/home/joe/apps"), "file:/home/joe/apps");
  for (const std::string p :
       {std::string(), std::string("Local"), std::string("nicotina"), std::string("file:"),
        std::string("remote:"), std::string("remote:https://apps.example.org/orrery"),
        std::string("remote:ftp://apps.example.org"), std::string("remote:https://joe@x.test"),
        std::string("file:/a\nb"), "file:/" + std::string(5000, 'a')}) {
    EXPECT_FALSE(CredentialStore::valid_principal(p)) << p;
    EXPECT_EQ(CredentialStore().for_principal(p), nullptr) << p;
  }
}

TEST(NetCredentialPrincipals, TheFileKeepsEachLinesPrincipal) {
  TempDir dir;
  const fs::path file = dir.path / "creds";
  const Origin tx = origin("https://tx.wtf"), apps = origin("https://apps.example.org"),
               notes = origin("https://notes.example");
  const std::string mine = "cmVtb3RlLXByaW5jaXBhbHMtdG9rZW4";
  const std::string theirs = "ZmlsZS1wcmluY2lwYWxzLXRva2VuLTE";
  {
    CredentialStore store(file.string());
    ASSERT_TRUE(store.capture("txwtf", tx, kToken));
    ASSERT_TRUE(
        store.for_principal("remote:https://apps.example.org")->capture("txwtf", apps, mine));
    ASSERT_TRUE(store.for_principal("file:/home/joe/My Apps")->capture("notes", notes, theirs));
  }
  const std::string text = read_file(file);
  EXPECT_NE(text.find("# cvc credentials v2"), std::string::npos) << text;
  EXPECT_NE(text.find("\nlocal txwtf https://tx.wtf " + kToken + "\n"), std::string::npos) << text;
  EXPECT_NE(
      text.find("\nremote:https://apps.example.org txwtf https://apps.example.org " + mine + "\n"),
      std::string::npos)
      << text;
  EXPECT_NE(text.find("\nfile:/home/joe/My%20Apps notes https://notes.example " + theirs + "\n"),
            std::string::npos)
      << "a space in a directory stays inside its word: " << text;
  CredentialStore again(file.string());
  std::string why;
  ASSERT_TRUE(again.load(&why)) << why;
  EXPECT_EQ(again.token_for("txwtf", tx), kToken);
  EXPECT_FALSE(again.token_for("txwtf", apps));
  EXPECT_EQ(again.for_principal("remote:https://apps.example.org")->token_for("txwtf", apps), mine);
  EXPECT_EQ(again.for_principal("file:/home/joe/My Apps")->token_for("notes", notes), theirs);
  EXPECT_FALSE(again.has("notes"));
}

// A file written before principals were kept: its three-word lines are the local principal's, and
// the next change writes them in the new form.
TEST(NetCredentialPrincipals, AnOldFilesLinesLoadAsLocal) {
  TempDir dir;
  const fs::path file = dir.path / "creds";
  {
    std::ofstream out(file, std::ios::binary);
    out << "# cvc credentials v1: <name> <origin> <token> a line. Owner-only;\n"
           "# these are secrets. Written by the host; do not edit.\n"
           "txwtf https://tx.wtf "
        << kToken << "\n";
  }
  fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
  CredentialStore store(file.string());
  std::string why;
  ASSERT_TRUE(store.load(&why)) << why;
  const Origin tx = origin("https://tx.wtf");
  EXPECT_EQ(store.token_for("txwtf", tx), kToken);
  EXPECT_FALSE(store.for_principal("remote:https://apps.example.org")->has("txwtf"));
  ASSERT_TRUE(store.capture("other", tx, "YW5vdGhlci10b2tlbi12YWx1ZQ"));
  EXPECT_NE(read_file(file).find("\nlocal txwtf https://tx.wtf " + kToken + "\n"),
            std::string::npos)
      << read_file(file);
}

TEST(NetCredentialPrincipals, AMalformedPrincipalIsRefusedWithoutQuotingTheLine) {
  TempDir dir;
  const fs::path file = dir.path / "creds";
  for (const std::string principal :
       {"nicotina", "remote:https://apps.example.org/orrery", "file:%zz", "file:"}) {
    {
      std::ofstream out(file, std::ios::binary | std::ios::trunc);
      out << "local txwtf https://tx.wtf " << kToken << "\n"
          << principal << " txwtf https://tx.wtf " << kToken << "\n";
    }
    fs::permissions(file, fs::perms::owner_read | fs::perms::owner_write);
    CredentialStore store(file.string());
    std::string why;
    EXPECT_FALSE(store.load(&why)) << principal;
    EXPECT_NE(why.find("line 2"), std::string::npos) << why;
    EXPECT_EQ(why.find(kToken), std::string::npos) << why;
    EXPECT_FALSE(store.has("txwtf")) << "nothing loaded";
  }
}

// --- the capture's JSON scan and the blanking --------------------------------------------------

TEST(NetCapture, TakesTheFieldAndLeavesEveryOtherByte) {
  std::string body =
      "{\"user\": {\"name\": \"joe\", \"token\": \"not-this\"}, \"expires\": 1730000000,"
      " \"token\": \"" +
      kToken + "\", \"session_uuid\": \"abc\"}";
  const std::string expect =
      "{\"user\": {\"name\": \"joe\", \"token\": \"not-this\"}, \"expires\": "
      "1730000000, \"token\": \"[redacted]\", \"session_uuid\": \"abc\"}";
  std::string token;
  ASSERT_TRUE(cvc::net::take_json_string(body, "token", token));
  EXPECT_EQ(token, kToken);
  EXPECT_EQ(body, expect);

  std::string nested = "{\"data\": {\"auth\": {\"token\": \"x\\u0041\\/y\"}}}";
  ASSERT_TRUE(cvc::net::take_json_string(nested, "data.auth.token", token));
  EXPECT_EQ(token, "xA/y") << "escapes decoded";
  EXPECT_EQ(nested, "{\"data\": {\"auth\": {\"token\": \"[redacted]\"}}}");
}

TEST(NetCapture, NoStringNoChange) {
  for (const std::string &text : {std::string("{\"token\": 42}"), std::string("{\"other\": \"x\"}"),
                                  std::string("[\"token\"]"), std::string("not json"),
                                  std::string("{\"token\": \"unterminated}"), std::string(""),
                                  std::string("{\"a\": [1, {\"b\": 2}], \"token\" 3}")}) {
    std::string body = text, token;
    EXPECT_FALSE(cvc::net::take_json_string(body, "token", token)) << text;
    EXPECT_EQ(body, text);
  }
  std::string body = "{\"a\": [1, {\"b\": \"c\"}, null, true], \"token\": \"t\"}", token;
  EXPECT_TRUE(cvc::net::take_json_string(body, "token", token)) << "skips arrays and objects";
  EXPECT_EQ(token, "t");
}

TEST(NetCapture, RedactBlanksEveryCopy) {
  std::string text = "a " + kToken + " b " + kToken;
  EXPECT_EQ(cvc::net::redact(text, kToken), 2u);
  EXPECT_EQ(text, "a [redacted] b [redacted]");
  EXPECT_EQ(cvc::net::redact(text, ""), 0u);
}

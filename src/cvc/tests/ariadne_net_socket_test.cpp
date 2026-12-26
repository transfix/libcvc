// A document's TCP and TLS sockets, the net-* verbs (docs/ARIADNE.md §10.6,
// docs/roadmap/ARIADNE_NET_ENGINE.md N5): programs run through an AppRuntime with the network on
// (enable_net), against a hub on a connection engine of the test's own, in this process:
//   - connect, frames split on '|' across the hub's writes, send before and after connecting, a
//     change of framing, the status, and closing;
//   - the policy: an origin no line allows, tcp://* refusing loopback and private addresses (a
//     name that resolves to one too), and a private address allowed by its own line only;
//   - TLS: a pinned self-signed server, a wrong pin, a CA file;
//   - at most 64 sockets, and the options' errors.

#include <atomic>
#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/net_host.h>
#include <cvc/core/app.h>
#include <cvc/net/net_engine.h>
#include <cvc/state/state.h>
#include <gtest/gtest.h>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using cvc::ariadne::AppRuntime;
using cvc::ariadne::enable_net;
using cvc::ariadne::LaneProcess;
using cvc::ariadne::NetHostConfig;
using cvc::net::conn_id;
using cvc::net::framing;
using cvc::net::net_batch;
using cvc::net::net_engine;
using cvc::net::net_event;
using namespace std::chrono_literals;

const std::string kScope = "shell.includes.hub";

// src/arisrv/tests/tls/localhost.pem's keyprint (net_engine_test's kLocalhostKeyprint).
const char *kLocalhostKeyprint = "SHA256/IIEBTBXTOZZZOIPGLFDRH7JY6FA3TB6C2BR3H3XTF3ORG7USZCMQ";

// A hub on the test's own engine: it greets each connection with "$Lock x|$HubName a hub|" in
// three writes, answers each frame with "+" and the frame, and keeps what it was sent.
struct hub {
  net_engine e;
  cvc::net::listener_id l = 0;
  std::atomic<bool> stopping{false};
  std::mutex mu;
  std::vector<std::string> got;
  std::size_t accepted = 0;
  std::thread t;

  explicit hub(bool tls = false) {
    cvc::net::listener_options o;
    o.address = "127.0.0.1";
    o.frames = framing::delimited('|');
    if (tls) {
      o.tls.certificate_file = std::string(CVC_NET_TEST_TLS_DIR) + "/localhost.pem";
      o.tls.key_file = std::string(CVC_NET_TEST_TLS_DIR) + "/localhost.key";
    }
    std::string why;
    l = e.listen(o, &why);
    EXPECT_NE(l, 0u) << why;
    t = std::thread([this] { run(); });
  }
  ~hub() {
    stopping = true;
    t.join();
    e.stop();
  }
  std::uint16_t port() const { return e.port(l); }

  void run() {
    net_batch b;
    while (!stopping) {
      if (!e.wait(b, 20ms))
        continue;
      for (const net_event &ev : b.events) {
        if (ev.kind == net_event::type::accepted) {
          {
            std::lock_guard<std::mutex> lock(mu);
            ++accepted;
          }
          e.send(ev.conn, "$Lo");
          std::this_thread::sleep_for(30ms);
          e.send(ev.conn, "ck x|$Hub");
          std::this_thread::sleep_for(30ms);
          e.send(ev.conn, "Name a hub|");
        } else if (ev.kind == net_event::type::frames) {
          for (std::string_view f : ev.frames) {
            {
              std::lock_guard<std::mutex> lock(mu);
              got.emplace_back(f);
            }
            e.send(ev.conn, "+" + std::string(f));
          }
        }
      }
    }
  }

  std::vector<std::string> frames() {
    std::lock_guard<std::mutex> lock(mu);
    return got;
  }
  std::size_t connections() {
    std::lock_guard<std::mutex> lock(mu);
    return accepted;
  }
};

NetHostConfig allow(std::vector<std::string> origins) {
  NetHostConfig c;
  c.enabled = true;
  c.allow = std::move(origins);
  return c;
}

std::string val(cvc::app &app, const std::string &key) {
  return cvc::state::instance(app)(kScope + "." + key).value();
}

// Run `program` as a program of kScope and drain until it ends: "" or why not.
std::string run(AppRuntime &art, const std::string &program) {
  bool ended = false;
  std::string how = "unset";
  LaneProcess p;
  p.program = program;
  p.name = "sockets";
  p.scope = kScope;
  p.done = [&](const std::string &h) {
    ended = true;
    how = h;
  };
  art.runtime().start_process(std::move(p));
  const auto until = std::chrono::steady_clock::now() + 30s;
  while (!ended && std::chrono::steady_clock::now() < until) {
    art.drain();
    if (!ended)
      std::this_thread::sleep_for(2ms);
  }
  return ended ? how : "timed out";
}

std::string quoted(const std::string &s) { return "\"" + s + "\""; }

// DSL, inline in a program's body (its variables are the program's): wait, up to `tries`
// seconds, until socket `h` has had `n` frames or a close; the event types go in `types`, the
// frames (as UTF-8) in `frames`, a connect's info in `info`, and a close in `reason` and `message`.
std::string take(const std::string &h, int n, int tries) {
  return " (set i 0)"
         " (while (and (< i " +
         std::to_string(tries) + ") (< (length frames) " + std::to_string(n) +
         ") (= reason \"\"))"
         "   (for e (net-recv " +
         h +
         " 1)"
         "     (append types (get-attr e \"type\"))"
         "     (if (= (get-attr e \"type\") \"frames\")"
         "         (for f (get-attr e \"data\") (append frames (bytes.decode f \"utf-8\")))"
         "         #f)"
         "     (if (= (get-attr e \"type\") \"connected\") (set info (get-attr e \"info\")) #f)"
         "     (if (= (get-attr e \"type\") \"closed\")"
         "         (begin (set reason (get-attr e \"reason\"))"
         "                (set message (get-attr e \"message\")))"
         "         #f))"
         "   (set i (+ i 1)))";
}

std::string with_take(const std::string &body) {
  return "(begin (set types (list)) (set frames (list)) (set reason \"\") (set message \"\")"
         " (set info (dict \"peer\" \"\" \"tls_peer_keyprint\" \"\"))" +
         body + ")";
}

TEST(NetSockets, ConnectSendReceiveReframeAndClose) {
  hub h;
  cvc::app app;
  const std::string origin = "tcp://127.0.0.1:" + std::to_string(h.port());
  ASSERT_EQ(enable_net(app, allow({origin})), "");
  AppRuntime art(app, "shell");
  ASSERT_EQ(
      run(art, with_take(" (set s (net-connect " + quoted(origin) +
                         " (dict \"framing\" (dict \"delimiter\" \"|\") \"timeout\" 5)))"
                         " (state-set \"t.handle\" s)"
                         " (state-set \"t.open_at_once\" (net-open? s))"
                         " (net-send s \"$Supports NoHello|\")" // before it is connected
                         + take("s", 3, 10) +
                         " (net-send s (string.encode \"$Key k|\" \"utf-8\"))" + take("s", 4, 10) +
                         " (net-set-framing s \"raw\")"
                         " (net-send s \"$MyINFO x|\")" +
                         take("s", 5, 10) +
                         " (state-set \"t.types\" (string.join types \",\"))"
                         " (state-set \"t.frames\" (string.join frames \"/\"))"
                         " (state-set \"t.peer\" (get-attr info \"peer\"))"
                         " (state-set \"t.open\" (net-open? s))"
                         " (set st (net-status s))"
                         " (state-set \"t.state\" (get-attr st \"state\"))"
                         " (state-set \"t.sent\" (get-attr st \"sent\"))"
                         " (state-set \"t.received\" (get-attr st \"received\"))"
                         " (state-set \"t.closed\" (net-close s))"
                         " (state-set \"t.again\" (net-close s))"
                         " (state-set \"t.after\" (net-open? s))"
                         " (state-set \"t.gone\" (if (= (net-status s) nil) \"yes\" \"no\"))")),
      "");
  EXPECT_EQ(val(app, "t.handle").rfind("tcp:", 0), 0u) << val(app, "t.handle");
  EXPECT_EQ(val(app, "t.open_at_once"), "false") << "it connects in the background";
  EXPECT_EQ(val(app, "t.types").rfind("connected,", 0), 0u) << val(app, "t.types");
  EXPECT_EQ(val(app, "t.frames"),
            "$Lock x|/$HubName a hub|/+$Supports NoHello|/+$Key k|/+$MyINFO x|");
  EXPECT_EQ(val(app, "t.peer"), "127.0.0.1:" + std::to_string(h.port()));
  EXPECT_EQ(val(app, "t.open"), "true");
  EXPECT_EQ(val(app, "t.state"), "open");
  EXPECT_EQ(val(app, "t.sent"), "35"); // 18 + 7 + 10
  EXPECT_EQ(val(app, "t.received"), "61");
  EXPECT_EQ(val(app, "t.closed"), "true");
  EXPECT_EQ(val(app, "t.again"), "false") << "a forgotten handle is no error";
  EXPECT_EQ(val(app, "t.after"), "false");
  EXPECT_EQ(val(app, "t.gone"), "yes");
  EXPECT_EQ(h.frames(), (std::vector<std::string>{"$Supports NoHello|", "$Key k|", "$MyINFO x|"}));
}

TEST(NetSockets, ThePolicyRefusesAnOriginNoLineAllowsAndPrivateAddressesByWildcard) {
  hub h;
  cvc::app app;
  const std::string port = std::to_string(h.port());
  ASSERT_EQ(enable_net(app, allow({"tcp://*", "tcp://localhost:" + port})), "");
  AppRuntime art(app, "shell");
  // An origin no line allows (tcps has no wildcard here): refused at the call.
  ASSERT_EQ(run(art, "(state-set \"t.tls\" (try (net-connect \"tcps://127.0.0.1:" + port +
                         "\") (catch (x) (get-attr x \"message\"))))"),
            "");
  EXPECT_NE(val(app, "t.tls")
                .find("refused: tcps://127.0.0.1:" + port + " is not an origin this host allows"),
            std::string::npos)
      << val(app, "t.tls");
  // The wildcard lets the connect start, but no loopback or private address is reached: neither
  // an address written so, nor a name that resolves to one, not even with a line naming it.
  for (const std::string &url :
       {"tcp://127.0.0.1:" + port, std::string("tcp://10.0.0.1:411"), "tcp://localhost:" + port}) {
    ASSERT_EQ(run(art, with_take(" (set s (net-connect " + quoted(url) + "))" + take("s", 1, 10) +
                                 " (state-set \"t.types\" (string.join types \",\"))"
                                 " (state-set \"t.reason\" reason)"
                                 " (state-set \"t.message\" message)"
                                 " (state-set \"t.state\" (get-attr (net-status s) \"state\"))"
                                 " (net-close s)")),
              "")
        << url;
    EXPECT_EQ(val(app, "t.types"), "closed") << url;
    EXPECT_EQ(val(app, "t.reason"), "address_refused") << url;
    EXPECT_NE(val(app, "t.message").find("is not a public address"), std::string::npos)
        << url << ": " << val(app, "t.message");
    EXPECT_EQ(val(app, "t.state"), "closed") << url;
    if (url.find("127.0.0.1") != std::string::npos)
      EXPECT_NE(val(app, "t.message").find("allow tcp://127.0.0.1:" + port), std::string::npos)
          << "the refusal says which line would allow it: " << val(app, "t.message");
  }
  std::this_thread::sleep_for(100ms);
  EXPECT_EQ(h.connections(), 0u) << "nothing reached the hub";
}

TEST(NetSockets, AtMostSixtyFourSocketsAndTheOptionsErrors) {
  hub h;
  cvc::app app;
  const std::string origin = "tcp://127.0.0.1:" + std::to_string(h.port());
  ASSERT_EQ(enable_net(app, allow({origin})), "");
  AppRuntime art(app, "shell");
  ASSERT_EQ(run(art, "(begin (set hs (list))"
                     " (for i (range 0 64) (append hs (net-connect " +
                         quoted(origin) +
                         ")))"
                         " (state-set \"t.more\" (try (net-connect " +
                         quoted(origin) +
                         ") (catch (x) (get-attr x \"message\"))))"
                         " (net-close (nth hs 0))"
                         " (state-set \"t.after_close\" (try (net-connect " +
                         quoted(origin) +
                         ") (catch (x) (get-attr x \"message\"))))"
                         " (for s hs (net-close s)))"),
            "");
  EXPECT_NE(val(app, "t.more").find("too many open sockets (64)"), std::string::npos)
      << val(app, "t.more");
  EXPECT_EQ(val(app, "t.after_close").rfind("tcp:", 0), 0u) << val(app, "t.after_close");

  const auto error_of = [&](const std::string &call) {
    EXPECT_EQ(
        run(art, "(state-set \"t.err\" (try " + call + " (catch (x) (get-attr x \"message\"))))"),
        "");
    return val(app, "t.err");
  };
  EXPECT_NE(error_of("(net-connect \"http://127.0.0.1:80\")").find("tcp:// or tcps://"),
            std::string::npos);
  EXPECT_NE(error_of("(net-connect \"tcp://127.0.0.1\")").find("no port"), std::string::npos);
  EXPECT_NE(error_of("(net-connect " + quoted(origin) + " (dict \"framing\" \"lines\"))")
                .find("a framing is"),
            std::string::npos);
  EXPECT_NE(error_of("(net-connect " + quoted(origin) +
                     " (dict \"framing\" (dict \"delimiter\" \"||\")))")
                .find("one byte"),
            std::string::npos);
  EXPECT_NE(error_of("(net-connect " + quoted(origin) + " (dict \"tls\" (dict)))")
                .find("'tls' is for a tcps:// URL"),
            std::string::npos);
  EXPECT_NE(error_of("(net-connect " + quoted(origin) + " (dict \"max_frame\" 0))")
                .find("'max_frame' is 1 to"),
            std::string::npos);
  EXPECT_NE(error_of("(net-poll \"tcp:999\")").find("no socket 'tcp:999'"), std::string::npos);
  EXPECT_NE(error_of("(net-send \"tcp:999\" \"x\")").find("no socket"), std::string::npos);
}

TEST(NetSockets, TlsWithAPinACaFileAndAWrongPin) {
  if (!net_engine::tls_available())
    GTEST_SKIP() << "libcvc built without TLS";
  hub h(true);
  cvc::app app;
  const std::string origin = "tcps://127.0.0.1:" + std::to_string(h.port());
  ASSERT_EQ(enable_net(app, allow({origin})), "");
  AppRuntime art(app, "shell");
  const std::string ca = std::string(CVC_NET_TEST_TLS_DIR) + "/ca.pem";
  const auto connect = [&](const std::string &tls) {
    EXPECT_EQ(run(art, with_take(" (set s (net-connect " + quoted(origin) +
                                 " (dict \"framing\" (dict \"delimiter\" \"|\") \"tls\" " + tls +
                                 ")))" + take("s", 2, 10) +
                                 " (state-set \"t.frames\" (string.join frames \"/\"))"
                                 " (state-set \"t.reason\" reason)"
                                 " (state-set \"t.message\" message)"
                                 " (state-set \"t.keyprint\" (get-attr info \"tls_peer_keyprint\"))"
                                 " (state-set \"t.version\" (get-attr (net-status s) "
                                 "\"tls_version\"))"
                                 " (net-close s)")),
              "");
  };
  connect("(dict \"verify\" \"none\" \"pin\" " + quoted(kLocalhostKeyprint) + ")");
  EXPECT_EQ(val(app, "t.frames"), "$Lock x|/$HubName a hub|") << val(app, "t.message");
  EXPECT_EQ(val(app, "t.keyprint"), kLocalhostKeyprint);
  EXPECT_FALSE(val(app, "t.version").empty());

  connect("(dict \"ca\" " + quoted(ca) + ")"); // verify ca_file, the address checked
  EXPECT_EQ(val(app, "t.frames"), "$Lock x|/$HubName a hub|") << val(app, "t.message");

  connect("(dict \"verify\" \"none\" \"pin\" "
          "\"SHA256/AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA\")");
  EXPECT_EQ(val(app, "t.reason"), "pin_mismatch");
  EXPECT_EQ(val(app, "t.message"),
            std::string("the server's certificate is ") + kLocalhostKeyprint);
  EXPECT_EQ(val(app, "t.frames"), "");

  connect("(dict)"); // verify system: the test CA is nobody's root
  EXPECT_EQ(val(app, "t.reason"), "tls_verify");

  EXPECT_EQ(run(art, "(state-set \"t.err\" (try (net-connect " + quoted(origin) +
                         " (dict \"tls\" (dict \"verfy\" \"none\")))"
                         " (catch (x) (get-attr x \"message\"))))"),
            "");
  EXPECT_NE(val(app, "t.err").find("not 'verfy'"), std::string::npos) << val(app, "t.err");
}

} // namespace

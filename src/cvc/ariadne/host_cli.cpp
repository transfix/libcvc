// The command line every Ariadne runtime shares — see inc/cvc/ariadne/host_cli.h.
//
// boost::program_options reads the runtime's flags: it splits --flag=value and --flag value, knows
// which flags take a value, and rejects one it does not know or one missing its value. Two things
// are this file's own: the first argument that is not a flag (or the one after "--") is the
// document, and it and everything after it are the document's, never the runtime's; and the
// flags' meaning (a repeated flag's last value wins, repeatable ones collect).

#include <algorithm>
#include <boost/program_options.hpp>
#include <cctype>
#include <charconv>
#include <cmath>              // isfinite (--action-time)
#include <cstdlib>            // strtod (--settle, --timeout, --action-time)
#include <cvc/ariadne/bind.h> // resolve_bind, write (--set)
#include <cvc/ariadne/doc_coverage.h> // set_coverage_env (--coverage)
#include <cvc/ariadne/host_cli.h>
#include <cvc/net/credentials.h>
#include <cvc/net/net_policy.h>
#include <cvc/net/oidc.h>
#include <cvc/state/state.h> // state_exec.policy (--exec-policy)
#ifdef CVC_ENABLE_WS
#include <cvc/state/state_transport_ws.h> // dials_wss: --relay's help names wss:// where it holds
#endif

namespace cvc {
namespace ariadne {

namespace {

namespace po = boost::program_options;

constexpr const char *kValueFlags[] = {"--prefix",
                                       "--component-path",
                                       "--backend",
                                       "--fps",
                                       "--width",
                                       "--height",
                                       "--frames",
                                       "--png",
                                       "--mp4",
                                       "--seconds",
                                       "--graphics",
                                       "--image",
                                       "--set",
                                       "--cell-size",
                                       "--net-allow",
                                       "--net-policy",
                                       "--credential-store",
                                       "--credential-env",
                                       "--e2ee-store",
                                       "--settings-dir",
                                       "--appearance",
                                       "--settle",
                                       "--click",
                                       "--input",
                                       "--timeout",
                                       "--action-time",
                                       "--max-steps",
                                       "--log",
                                       "--coverage",
                                       "--oidc-issuer",
                                       "--oidc-client",
                                       "--oidc-redirect-uri",
                                       "--media-play",
                                       "--exec-policy",
                                       "--python-path",
                                       "--relay",
                                       "--relay-room",
                                       "--relay-ca",
                                       "--relay-credential",
                                       "--accept-moves",
                                       "--move-to",
                                       "--move-token",
                                       "--move-key",
                                       "--move-trust",
                                       "--move-name"};
constexpr const char *kBoolFlags[] = {
    "--no-mouse",          "--ansi",          "--net",          "--no-browser",
    "--no-saved-settings", "--move-insecure", kProcAllowAnyFlag};

bool is_general_flag(const std::string &a) {
  const std::string name = a.substr(0, a.find('='));
  for (const char *f : kValueFlags)
    if (name == f)
      return true;
  for (const char *f : kProcValueFlags)
    if (name == f)
      return true;
  for (const char *f : kBoolFlags)
    if (name == f)
      return true;
  return false;
}

bool to_int(const std::string &s, int &out) {
  const auto [end, ec] = std::from_chars(s.data(), s.data() + s.size(), out);
  return !s.empty() && ec == std::errc() && end == s.data() + s.size();
}

// The document and its arguments, as one option with no name: the first argument that is not a
// flag, or the one after "--", and everything after it.
std::vector<po::option> take_document(std::vector<std::string> &args) {
  if (args.empty())
    return {};
  const std::string &a = args.front();
  std::size_t from = 0;
  if (a == "--")
    from = 1;
  else if (!a.empty() && a[0] == '-')
    return {}; // a flag: program_options' own parsers read it
  po::option doc;
  doc.position_key = 0;
  doc.value.assign(args.begin() + static_cast<std::ptrdiff_t>(from), args.end());
  doc.original_tokens = doc.value;
  args.clear();
  if (doc.value.empty())
    return {}; // "--" with nothing after it
  return {doc};
}

po::options_description describe(const std::vector<std::string> &extra_flags) {
  po::options_description desc;
  desc.add_options()("help,h", po::bool_switch());
  for (const char *f : kValueFlags)
    desc.add_options()(f + 2, po::value<std::string>());
  for (const char *f : kProcValueFlags)
    desc.add_options()(f + 2, po::value<std::string>());
  for (const char *f : kBoolFlags)
    desc.add_options()(f + 2, po::bool_switch());
  for (const std::string &f : extra_flags)
    if (f.rfind("--", 0) == 0 && !is_general_flag(f))
      desc.add_options()(f.c_str() + 2, po::bool_switch());
  return desc;
}

// The runtime's flags in `o`, from the parsed options. False with o.error set.
bool apply(const po::option &opt, HostOptions &o) {
  const std::string a = "--" + opt.string_key;
  const std::string value = opt.value.empty() ? std::string() : opt.value.front();
  if (opt.string_key == "help") {
    o.help = true;
  } else if (a == "--no-mouse") {
    o.mouse = false;
  } else if (a == "--ansi") {
    o.ansi = true;
  } else if (a == "--net") {
    o.net.enabled = true;
  } else if (a == "--no-browser") {
    o.net.oidc.no_browser = true;
  } else if (a == "--no-saved-settings") {
    o.saved_settings = false;
  } else if (a == "--move-insecure") {
    o.move_insecure = true;
  } else if (a == kProcAllowAnyFlag) {
    o.proc.allow_any = true; // a flag only: never a policy line (proc_host.h)
  } else if (!is_general_flag(a)) {
    o.extra_flags.push_back(a); // one of the runtime's own
  } else if (a == "--fps" || a == "--width" || a == "--height" || a == "--frames") {
    int n = 0;
    if (!to_int(value, n) || n < 0) {
      o.error = a + " needs a whole number, not '" + value + "'";
      return false;
    }
    (a == "--fps" ? o.fps : a == "--width" ? o.width : a == "--height" ? o.height : o.frames) = n;
  } else if (a == "--click") {
    if (value.empty()) {
      o.error = "--click needs the text to click";
      return false;
    }
    o.clicks.push_back(value);
  } else if (a == "--input") {
    if (value.empty()) {
      o.error = "--input needs a script file, or - for stdin";
      return false;
    }
    o.input = value;
  } else if (a == "--settle") {
    char *end = nullptr;
    const double t = std::strtod(value.c_str(), &end);
    if (value.empty() || end != value.c_str() + value.size() || !(t > 0)) {
      o.error = "--settle needs a number of seconds above 0, not '" + value + "'";
      return false;
    }
    o.settle = t;
  } else if (a == "--seconds") {
    char *end = nullptr;
    const double t = std::strtod(value.c_str(), &end);
    if (value.empty() || end != value.c_str() + value.size() || !(t > 0) || !std::isfinite(t)) {
      o.error = "--seconds needs a number of seconds above 0, not '" + value + "'";
      return false;
    }
    o.seconds = t;
  } else if (a == "--timeout") {
    char *end = nullptr;
    const double t = std::strtod(value.c_str(), &end);
    if (value.empty() || end != value.c_str() + value.size() || !(t > 0)) {
      o.error = "--timeout needs a number of seconds above 0, not '" + value + "'";
      return false;
    }
    o.timeout = t;
  } else if (a == "--action-time") {
    char *end = nullptr;
    const double t = std::strtod(value.c_str(), &end);
    if (value.empty() || end != value.c_str() + value.size() || !(t >= 0) || !std::isfinite(t)) {
      o.error = "--action-time needs a number of seconds, 0 or more, not '" + value + "'";
      return false;
    }
    o.action_time = t;
  } else if (a == "--max-steps") {
    std::int64_t n = 0;
    const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), n);
    if (value.empty() || ec != std::errc() || end != value.data() + value.size() || n < 0) {
      o.error = "--max-steps needs a whole number of steps, 0 or more, not '" + value + "'";
      return false;
    }
    o.max_steps = n;
  } else if (a == "--prefix") {
    o.prefix = value;
  } else if (a == "--component-path") {
    o.component_paths.push_back(value);
  } else if (a == "--backend") {
    o.backend = value;
  } else if (a == "--png") {
    o.png = value;
  } else if (a == "--mp4") {
    o.mp4 = value;
  } else if (a == "--log") {
    o.log = value;
  } else if (a == "--coverage") {
    if (value.empty()) {
      o.error = "--coverage needs a directory";
      return false;
    }
    // ACV-5 CVC_ARI_COVERAGE for this process, before it makes its app, and for the processes it
    // starts (a sandboxed application's, SH17): each writes its own shard there.
    o.coverage = set_coverage_env(value);
  } else if (a == "--settings-dir") {
    if (value.empty()) {
      o.error = "--settings-dir needs a directory";
      return false;
    }
    o.settings_dir = value;
  } else if (a == "--appearance") {
    if (value.empty()) {
      o.error = "--appearance needs a theme: default, an installed theme's id, or a theme "
                "document's path";
      return false;
    }
    o.appearance = value;
  } else if (a == "--graphics") {
    if (value != "auto" && value != "kitty" && value != "sixel" && value != "iterm" &&
        value != "color" && value != "mono") {
      o.error = "--graphics is auto, kitty, sixel, iterm, color or mono, not '" + value + "'";
      return false;
    }
    o.graphics = value;
  } else if (a == "--media-play") {
    if (value != "auto" && value != "always" && value != "never") {
      o.error = "--media-play is auto, always or never, not '" + value + "'";
      return false;
    }
    o.media_play = value;
  } else if (a == "--exec-policy") {
    if (value != "round_robin" && value != "priority" && value != "priority_rr") {
      o.error = "--exec-policy is round_robin, priority or priority_rr, not '" + value + "'";
      return false;
    }
    o.exec_policy = value;
  } else if (a.rfind("--proc-", 0) == 0) {
    if (std::string why = apply_proc_flag(o.proc, a, value); !why.empty()) {
      o.error = why;
      return false;
    }
  } else if (a == "--python-path") {
    o.python_path.push_back(value);
  } else if (a == "--relay") {
    o.relay = value;
  } else if (a == "--relay-room") {
    o.relay_room = value;
  } else if (a == "--relay-ca") {
    o.relay_ca = value;
  } else if (a == "--relay-credential") {
    o.relay_credential = value;
  } else if (a == "--accept-moves") {
    o.accept_moves = value;
  } else if (a == "--move-to") {
    o.move_to = value;
  } else if (a == "--move-token") {
    o.move_token = value;
  } else if (a == "--move-key") {
    o.move_key = value;
  } else if (a == "--move-trust") {
    o.move_trust.push_back(value);
  } else if (a == "--move-name") {
    o.move_name = value;
  } else if (a == "--image") {
    const std::size_t at = value.find('=');
    if (at == std::string::npos || at == 0 || at + 1 == value.size()) {
      o.error = "--image is NAME=FILE, not '" + value + "'";
      return false;
    }
    o.images.emplace_back(value.substr(0, at), value.substr(at + 1));
  } else if (a == "--set") {
    std::pair<std::string, std::string> kv;
    if (!parse_state_set(value, kv)) {
      o.error = "--set is KEY=VALUE, not '" + value + "'";
      return false;
    }
    o.sets.push_back(std::move(kv));
  } else if (a == "--cell-size") {
    const std::size_t x = value.find('x');
    int w = 0, h = 0;
    if (x == std::string::npos || !to_int(value.substr(0, x), w) ||
        !to_int(value.substr(x + 1), h) || w <= 0 || h <= 0) {
      o.error = "--cell-size is WxH in pixels, not '" + value + "'";
      return false;
    }
    o.cell_w = w;
    o.cell_h = h;
  } else if (a == "--net-allow") {
    std::string why;
    if (!cvc::net::parse_origin_spec(value, &why)) {
      o.error = "--net-allow: " + why;
      return false;
    }
    o.net.allow.push_back(value);
    o.net.enabled = true;
  } else if (a == "--net-policy") {
    o.net.policy_files.push_back(value);
    o.net.enabled = true;
  } else if (a == "--credential-store") {
    if (value.empty()) {
      o.error = "--credential-store needs a name or a path";
      return false;
    }
    o.net.credential_store = value;
    o.net.enabled = true;
  } else if (a == "--e2ee-store") {
    if (value.empty()) {
      o.error = "--e2ee-store needs a name or a path";
      return false;
    }
    o.net.e2ee_store = value;
    o.net.enabled = true;
  } else if (a == "--credential-env") {
    const std::size_t eq = value.find('=');
    const std::string name = value.substr(0, eq == std::string::npos ? 0 : eq);
    const std::string var = eq == std::string::npos ? std::string() : value.substr(eq + 1);
    const bool var_ok = !var.empty() && !std::isdigit(static_cast<unsigned char>(var[0])) &&
                        std::all_of(var.begin(), var.end(), [](char c) {
                          return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                        });
    if (!cvc::net::CredentialStore::valid_name(name) || !var_ok) {
      o.error = "--credential-env is NAME=VAR (a credential name and an environment variable), "
                "not '" +
                value + "'";
      return false;
    }
    o.net.credential_env.emplace_back(name, var);
    o.net.enabled = true;
  } else if (a == "--oidc-issuer") {
    if (const std::string why = cvc::net::oidc::check_issuer(value); !why.empty()) {
      o.error = "--oidc-issuer: " + why;
      return false;
    }
    o.net.oidc.issuers.push_back(value);
    o.net.enabled = true;
  } else if (a == "--oidc-client") {
    // ISSUER=CLIENT_ID: an issuer has no query, so its first '=' ends it.
    const std::size_t eq = value.find('=');
    const std::string issuer = value.substr(0, eq);
    const std::string client = eq == std::string::npos ? std::string() : value.substr(eq + 1);
    if (eq == std::string::npos || client.empty() ||
        !cvc::net::oidc::check_issuer(issuer).empty()) {
      o.error = "--oidc-client is ISSUER=CLIENT_ID (an issuer URL and the client's id), not '" +
                value + "'";
      return false;
    }
    o.net.oidc.clients.emplace_back(issuer, client);
    o.net.enabled = true;
  } else if (a == "--oidc-redirect-uri") {
    std::string why;
    if (!cvc::net::parse_origin(value, &why)) {
      o.error = "--oidc-redirect-uri: " + why;
      return false;
    }
    o.net.oidc.redirect_uri = value;
  }
  return true;
}

} // namespace

HostOptions parse_host_args(int argc, const char *const *argv,
                            const std::vector<std::string> &extra_flags) {
  HostOptions o;
  if (argc < 2) {
    o.error = "no command given";
    return o;
  }
  o.command = argv[1];
  if (o.command == "-h" || o.command == "--help" || o.command == "help") {
    o.help = true;
    return o;
  }
  const std::vector<std::string> args(argv + 2, argv + argc);
  namespace style = po::command_line_style;
  po::parsed_options parsed(nullptr);
  try {
    parsed = po::command_line_parser(args)
                 .options(describe(extra_flags))
                 .style(style::allow_long | style::long_allow_adjacent | style::long_allow_next |
                        style::allow_short | style::short_allow_next | style::allow_dash_for_short)
                 .extra_style_parser(take_document)
                 .run();
  } catch (const po::unknown_option &e) {
    o.error =
        "unknown option '" + e.get_option_name() + "' (a document's own options go after its path)";
    return o;
  } catch (const po::invalid_command_line_syntax &e) {
    const std::string name = e.get_option_name();
    if (e.kind() == po::invalid_command_line_syntax::missing_parameter)
      o.error = name + " needs a value";
    else if (e.kind() == po::invalid_command_line_syntax::extra_parameter)
      o.error = name + " takes no value";
    else
      o.error = e.what();
    return o;
  } catch (const po::error &e) {
    o.error = e.what();
    return o;
  }
  std::vector<std::string> positional; // the document, then its own arguments
  for (const po::option &opt : parsed.options) {
    if (opt.string_key.empty()) { // program_options may hand them back one option each
      positional.insert(positional.end(), opt.value.begin(), opt.value.end());
      continue;
    }
    if (!apply(opt, o))
      return o;
  }
  if (!positional.empty()) {
    o.doc = positional.front();
    o.doc_args.assign(positional.begin() + 1, positional.end());
  }
  // info describes the host, schema prints the .ari schema and move-key a move key (SH17h): none
  // takes a document.
  if (o.doc.empty() && !o.help && o.command != "info" && o.command != "schema" &&
      o.command != "move-key")
    o.error = "no document given";
  return o;
}

std::string host_flags_help() {
#ifdef CVC_ENABLE_WS
  const bool wss = cvc::state_transport_ws::dials_wss();
#else
  const bool wss = false;
#endif
  const char *relay =
      wss ? "  --relay URL            join the relay at URL (grpc://, grpcs://, ws:// or wss://),\n"
            "                         as a relay: block does; the room token is\n"
            "                         CVC_ARIADNE_ROOM_TOKEN\n"
          : "  --relay URL            join the relay at URL (grpc://, grpcs:// or ws://), as a\n"
            "                         relay: block does; the room token is "
            "CVC_ARIADNE_ROOM_TOKEN\n";
  const char *relay_ca =
      wss ? "  --relay-ca FILE        a grpcs:// or wss:// relay's CA certificate (default:\n"
            "                         gRPC's roots for grpcs://, the system's for wss://)\n"
          : "  --relay-ca FILE        a grpcs:// relay's CA certificate (default: gRPC's roots)\n";
  return "  --prefix P             the document's state root\n"
         "  --component-path DIR   a cvc:// component search dir (repeatable)\n"
         "  --backend NAME         the terminal backend: ftxui or tvision\n"
         "  --fps N                the interactive loop's frame rate\n"
         "  --no-mouse             no mouse input\n"
         "  --width W, --height H  snapshot size\n"
         "  --frames N             snapshot: frames to run before the capture; test: stop\n"
         "                         after N frames\n"
         "  --timeout S            test: fail a document still running after S seconds\n"
         "  --action-time S        test: how long one program may run (default: the --timeout;\n"
         "                         0.1 is a running app's, 0 no limit)\n"
         "  --max-steps N          test: how many steps one program may take (default 5000,\n"
         "                         a running app's; 0 no cap; a test's max_steps: wins)\n"
         "  --coverage DIR         write the run's document coverage (ari-coverage/1 shards)\n"
         "                         into DIR, as CVC_ARI_COVERAGE=DIR does\n"
         "  --ansi                 snapshot: keep colour escapes\n"
         "  --png FILE             snapshot: also write a PNG\n"
         "  --seconds S            snapshot: run the scene clock S seconds, --fps frames a\n"
         "                         second (default 30), each frame 1/fps of scene time\n"
         "  --mp4 FILE             snapshot: record those frames as an MP4 video (with\n"
         "                         --seconds; --frames N runs N frames first, unrecorded)\n"
         "  --log FILE             run: append each warning to FILE as it happens (or set\n"
         "                         ARIADNE_LOG=FILE)\n"
         "  --settle S             snapshot: with the network on, wait at most S seconds\n"
         "                         for the document to go idle (default 10)\n"
         "  --click TEXT           ari snapshot: after the frames, click where TEXT is drawn,\n"
         "                         as the mouse does, and wait for what it starts (repeatable,\n"
         "                         in order); a TEXT never drawn fails the snapshot\n"
         "  --input FILE           ari snapshot: then play the scripted input in FILE (keys,\n"
         "                         text, clicks, waits; - for stdin); a failed step fails it\n"
         "  --graphics MODE        images in a terminal: auto, kitty, sixel, iterm, color or mono\n"
         "  --image NAME=FILE      publish FILE's picture as NAME, for image: widgets\n"
         "  --set KEY=VALUE        set the state key KEY (under the document's root) before the\n"
         "                         document loads (repeatable); keys under viewers. (the camera:\n"
         "                         viewers.main.camera.orbit.*, .mode, ...) are set again after "
         "it,\n"
         "                         over the scene's first framing\n"
         "  --media-play WHEN      video: / audio: play here: auto (not over SSH), always,\n"
         "                         never\n"
         "  --exec-policy P        how the scheduler picks the documents' programs and guests:\n"
         "                         round_robin (the default), priority or priority_rr\n"
         "  --cell-size WxH        snapshot: a terminal cell's size in pixels\n"
         "  --net                  let the document use the network (off by default); in a\n"
         "                         browser it may reach the page's own origin\n"
         "  --net-allow ORIGIN     ... and reach ORIGIN, scheme://host[:port] (repeatable)\n"
         "  --net-policy FILE      ... with the allow and credential lines in FILE (repeatable)\n"
         "  --credential-store S   keep sign-in credentials across runs in S: a name in the\n"
         "                         user's config dir, or a path (not in a browser)\n"
         "  --credential-env N=V   credential N is the token in environment variable V, for\n"
         "                         this run only (a policy credential line binds N; not in a\n"
         "                         browser; unset V supplies nothing)\n"
         "  --e2ee-store S         keep end-to-end encryption keys in S (a name in the user's\n"
         "                         config dir, or a path) for the e2ee-* verbs; not in a browser\n"
         "  --no-saved-settings    run: keep nothing across runs (a document's saved: block)\n"
         "  --settings-dir DIR     run: keep a document's saved: settings in DIR, not in the\n"
         "                         user's config dir (cvc/shell)\n"
         "  --appearance THEME     draw in THEME this run (default, an installed theme's id, or a\n"
         "                         theme document's path), without the user's overrides; saves\n"
         "                         nothing\n"
         "  --oidc-issuer ISSUER   documents may sign in (oidc-sign-in) with ISSUER only; allows\n"
         "                         its origin (repeatable)\n"
         "  --oidc-client I=ID     sign in to issuer I as client ID, the launcher's registration\n"
         "                         (repeatable; pins I like --oidc-issuer)\n"
         "  --oidc-redirect-uri U  a browser page's redirect URI (default: the page's own URL)\n"
         "  --no-browser           never open a browser: sign-in uses a device code, and\n"
         "                         open-url shows the URL instead\n" +
         proc_flags_help() +
         "  --python-path DIR      a scripting host (arix, ariglx): put DIR on the embedded\n"
         "                         Python's sys.path (repeatable)\n" +
         std::string(relay) +
         "  --relay-room NAME      the relay's room (default: the block's, else standup)\n" +
         relay_ca +
         "  --relay-credential N   present the host's credential N (an OIDC sign-in's) to the\n"
         "                         relay instead of CVC_ARIADNE_ROOM_TOKEN\n"
         "  --accept-moves ADDR    take running applications other ari move here (off by\n"
         "                         default): HOST:PORT listens there (127.0.0.1:7781),\n"
         "                         relay:NAME answers as NAME in the --relay room; needs\n"
         "                         --move-token or --move-trust\n"
         "  --move-to ADDR         where Move to ari at (an application's menu) and (app-move)\n"
         "                         send one: HOST:PORT, or relay:NAME through the --relay room\n"
         "  --move-token SPEC      the token both ari share: FILE, file:FILE or env:NAME; an\n"
         "                         accepting ari writes a new FILE (owner-only) when there is\n"
         "                         none. Proved by HMAC-SHA256; it never crosses\n"
         "  --move-key SPEC        this ari's Ed25519 seed for moves (device, FILE or env:NAME);\n"
         "                         ari move-key prints its public key\n"
         "  --move-trust KEY       a sender's public key (hex), or a FILE of them, an accepting\n"
         "                         ari takes moves from (repeatable)\n"
         "  --move-name NAME       what this ari calls itself to the other (relay:NAME's NAME\n"
         "                         is the accepting ari's)\n"
         "  --move-insecure        moves with no proof of who sent them, for testing on one\n"
         "                         machine or a trusted LAN: an accepting ari takes a move\n"
         "                         from anyone who reaches it, and a sending one needs no\n"
         "                         token or key. The checksum is still checked\n";
}

std::string misplaced_flag_note(const std::string &runtime,
                                const std::vector<std::string> &doc_args) {
  for (const std::string &a : doc_args) {
    if (a == "--")
      break;
    if (is_general_flag(a))
      return runtime + ": note: '" + a.substr(0, a.find('=')) +
             "' comes after the document, so the document gets it, not " + runtime + "; put " +
             runtime + "'s own flags before the document path";
  }
  return {};
}

bool parse_state_set(const std::string &arg, std::pair<std::string, std::string> &out) {
  const std::size_t at = arg.find('=');
  if (at == std::string::npos || at == 0)
    return false;
  out = {arg.substr(0, at), arg.substr(at + 1)};
  return true;
}

void apply_state_sets(cvc::app &app, const std::string &prefix,
                      const std::vector<std::pair<std::string, std::string>> &sets) {
  for (const auto &[key, value] : sets)
    write<std::string>(app, resolve_bind(prefix, key), value);
}

std::vector<std::pair<std::string, std::string>>
view_state_sets(const std::vector<std::pair<std::string, std::string>> &sets) {
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto &kv : sets) {
    const std::string &key = kv.first;
    const bool relative = key.rfind("viewers.", 0) == 0;
    const bool absolute =
        !key.empty() && key[0] == '/' &&
        (key.rfind("/viewers.", 0) == 0 || key.find(".viewers.") != std::string::npos);
    if (relative || absolute)
      out.push_back(kv);
  }
  return out;
}

void apply_exec_policy(cvc::app &app, const HostOptions &o) {
  if (!o.exec_policy.empty())
    cvc::state::instance(app)("state_exec.policy").value(o.exec_policy);
}

} // namespace ariadne
} // namespace cvc

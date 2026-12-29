// The command line every Ariadne runtime shares (ari, arigl, arisrv):
//
//   <runtime> <command> [general flags] doc.ari [document args...]
//
// `<runtime> info [flags]` takes no document: it reports what the host provides (host_info.h).
//
// The runtime takes only the general flags below, and only before the document path. Everything
// after the path belongs to the document (doc_args.h), as with `python script.py args`: the
// document reads it as argv, or declares an args: block the runtime parses it against. A runtime
// may add a few boolean flags of its own (arigl's --terminal) through `extra_flags`.
//
//   --prefix P            the document's state root
//   --component-path DIR  a cvc:// component search dir (repeatable)
//   --backend NAME        the terminal backend: ftxui or tvision
//   --fps N               the interactive loop's frame rate
//   --no-mouse            no mouse input
//   --width W, --height H snapshot size (cells in a terminal, pixels in a window)
//   --frames N            snapshot: frames to run before the capture
//   --ansi                snapshot: keep colour escapes
//   --png FILE            snapshot: also write a PNG (where the runtime can render one)
//   --seconds S           snapshot: run the scene clock S seconds, --fps frames a second (30 by
//                         default), each frame exactly 1/fps of scene time (where the runtime
//                         has a scene: arigl in a window)
//   --mp4 FILE            snapshot: record those frames as an MP4 video (needs --seconds; a
//                         --frames N runs N frames first, unrecorded; cvc/media/video_writer.h)
//   --graphics MODE       how images draw in a terminal: auto, kitty, sixel, color or mono
//   --image NAME=FILE     publish the picture in FILE under NAME, for image: widgets (repeatable)
//   --set KEY=VALUE       write VALUE to the state key KEY under the document's state root before
//                         the document loads, so its nodes start from it (repeatable, in order)
//   --cell-size WxH       snapshot: a terminal cell's size in pixels, where it can't be asked
//   --net                 let the document use the network (net_host.h); off by default
//   --net-allow ORIGIN    ... and reach ORIGIN (repeatable; implies --net)
//   --net-policy FILE     ... with FILE's allow and credential lines (repeatable; implies --net)
//   --credential-store S  keep credentials across runs in S, a name or a path (implies --net)
//   --credential-env N=V  credential N is the token in environment variable V (repeatable)
//   --e2ee-store S        keep end-to-end encryption keys in S, a name or a path (implies --net)
//   --no-saved-settings   run: keep nothing across runs (a document's saved:, saved_settings.h)
//   --settings-dir DIR    run: keep a document's saved: settings in DIR (default: the user's
//                         config dir, cvc/shell)
//   --media-play WHEN     video: / audio: play here: auto (not over SSH), always or never
//   --exec-policy P       the app scheduler's policy, state_exec.policy: round_robin (the
//                         default), priority or priority_rr (apply_exec_policy)
//   --oidc-issuer ISSUER  documents may sign in with ISSUER only (repeatable; implies --net)
//   --oidc-client I=ID    sign in to issuer I as client ID (repeatable; implies --net)
//   --oidc-redirect-uri U a browser page's OAuth redirect URI
//   --no-browser          never open the user's browser (sign-in shows a device code instead)
//   --proc-allow LINE     let the outermost document run a program with the arguments LINE
//                         allows (proc_host.h, cvc/core/proc_policy.h; repeatable)
//   --proc-policy FILE    ... FILE's allow, env and limit lines (repeatable)
//   --proc-env NAME[=V]   programs also get NAME, from this environment or set to V (repeatable)
//   --proc-allow-any      the outermost document may run any program, with any arguments
//   --proc-max-live N, --proc-timeout S, --proc-max-output B, --proc-channel-capacity B,
//   --proc-kill-grace S, --proc-rate N
//                         its programs' limits (cvc::process::ProcLimits)
//   --python-path DIR     a scripting host (arix, ariglx): DIR on its Python's sys.path
//   (repeatable)
//   --relay URL           join the relay at URL, as a document's relay: block does (ari and the
//                         x hosts; relay_session.h); the room token comes from
//                         CVC_ARIADNE_ROOM_TOKEN, never the command line
//   --relay-room NAME     ... the relay's room (default: the block's, else standup)
//   --relay-ca FILE       ... a grpcs:// relay's CA certificate (default: gRPC's roots)
//   --relay-credential N  ... present the host's credential N (an OIDC sign-in's, say) instead
//                         of CVC_ARIADNE_ROOM_TOKEN, read again at every (re)join
//   --accept-moves ADDR   take running applications other ari move here (ari_move.h; off by
//                         default): HOST:PORT listens there, relay:NAME answers by NAME in the
//                         --relay room; needs --move-token or --move-trust
//   --move-to ADDR        where this ari's Move to ari at (and a verb without TO) moves one
//   --move-token SPEC     the token both ends share (FILE, file:FILE or env:NAME; an accepting
//                         ari makes FILE, 0600, when it is not there); it never crosses
//   --move-key SPEC       this ari's Ed25519 seed (device, FILE or env:NAME) to prove who it is
//   --move-trust KEY      a sender's public key, or a FILE of them, an accepting ari takes
//                         moves from (repeatable)
//   --move-name NAME      what this ari calls itself to the other (default: ari@HOST PID)
//
// boost::program_options reads them: --flag VALUE and --flag=VALUE both work, and an unknown flag
// or one missing its value is an error.
#pragma once

#include <cstdint>
#include <cvc/ariadne/net_host.h> // NetHostConfig
#include <cvc/ariadne/proc_host.h> // ProcHostConfig
#include <string>
#include <utility>
#include <vector>

namespace cvc {
class app;
namespace ariadne {

// snapshot's wait for the document's requests when --settle does not say (AppRuntime::settle).
inline constexpr double kDefaultSettleSeconds = 10.0;

struct HostOptions {
  std::string command;               // argv[1] (the runtime decides which it accepts)
  std::string doc;                   // the document path
  std::vector<std::string> doc_args; // everything after it
  std::string prefix;                // empty = the runtime's default
  std::vector<std::string> component_paths;
  std::string backend; // empty = the runtime's default
  int fps = 0;         // 0 = the backend's default
  bool mouse = true;
  int width = 0, height = 0, frames = 0; // 0 = the runtime's default
  // --settle SECONDS: how long snapshot waits, with the network on, for the document to go idle
  // after its frames; 0 = kDefaultSettleSeconds.
  double settle = 0;
  // --click TEXT (repeatable): ari snapshot, after its frames, clicks where each TEXT is drawn, in
  // order, as a person's mouse would (the left button pressed and released on its first cells),
  // and waits for what the click starts before the next. A test's way to follow a link or press a
  // button in a document that answers only the user's own input (request.open, ARIADNE_SHELL.md
  // 4.12).
  std::vector<std::string> clicks;
  // --input FILE (ari snapshot): a scripted input (docs/ARIADNE.md §13, input_script.h) played
  // after the frames and any --click, a step a frame; "-" reads it from stdin.
  std::string input;
  double timeout = 0; // --timeout SECONDS (ari test); 0 = the default
  // --action-time SECONDS (ari test): how long one program may run
  // (ariadne.limits.action_max_time); below 0 = the run's timeout, 0 = no limit.
  double action_time = -1;
  // --max-steps N (ari test): how many steps one program may take
  // (ariadne.limits.action_max_steps, 5000 in a running app); below 0 = that default, 0 = no cap.
  // A tests: case's own max_steps: replaces it for that case.
  std::int64_t max_steps = -1;
  bool ansi = false;
  std::string png;
  std::string mp4;      // --mp4 FILE: snapshot records its --seconds of frames as a video
  double seconds = 0;   // --seconds S: snapshot runs S seconds of scene time; 0 = not given
  std::string log;      // --log FILE: the run's warnings, appended as they happen (host_warnings.h)
  // --coverage DIR: document coverage on (ACV-5); parse_host_args sets CVC_ARI_COVERAGE to DIR,
  // made absolute, which this holds.
  std::string coverage;
  std::string graphics; // empty = auto (FtxuiBackend::Options::ImageColor)
  std::vector<std::pair<std::string, std::string>> images; // --image NAME=FILE, in order
  std::vector<std::pair<std::string, std::string>> sets;   // --set KEY=VALUE, in order
  int cell_w = 0, cell_h = 0;                              // --cell-size; 0 = ask the terminal
  // --no-saved-settings, --settings-dir DIR: whether `run` keeps a document's saved: settings
  // across runs (AppRuntime::set_settings_store), and where ("" = the user's config dir).
  bool saved_settings = true;
  std::string settings_dir;
  // --appearance THEME: the look this run draws in (AppRuntime::set_appearance), "" = the user's.
  std::string appearance;
  NetHostConfig net;                    // --net, --net-allow, --net-policy, --credential-store
  ProcHostConfig proc; // --proc-allow, --proc-policy, --proc-env, --proc-allow-any, the limits
  std::string media_play;               // --media-play auto|always|never; "" = auto (§5.13)
  std::string exec_policy; // --exec-policy round_robin|priority|priority_rr; "" = the app's
  std::vector<std::string> python_path; // --python-path DIR: a scripting host's sys.path entries
  std::string relay, relay_room, relay_ca; // --relay URL, --relay-room NAME, --relay-ca FILE
  std::string relay_credential;            // --relay-credential NAME
  // ARIADNE_SHELL_SH17.md 4.15 (SH17h) moving a running application between two ari: --accept-moves
  // ADDR, --move-to ADDR, --move-token SPEC, --move-key SPEC, --move-trust KEY|FILE (each, in
  // order) and --move-name NAME (ari_move.h's MoveHost::Options, read by the runtime).
  std::string accept_moves, move_to, move_token, move_key, move_name;
  std::vector<std::string> move_trust;
  bool move_insecure = false; // --move-insecure: moves with no proof of who sent them (testing)
  std::vector<std::string> extra_flags; // the runtime's own flags that were given
  bool help = false;                    // -h / --help, or `help` as the command
  std::string error;                    // a usage error: print it with the usage and exit 2
};

// Parse argv. `extra_flags` names the runtime's own boolean flags (e.g. {"--terminal"}). Never
// throws; a problem is reported in `error`.
HostOptions parse_host_args(int argc, const char *const *argv,
                            const std::vector<std::string> &extra_flags = {});

// The general flags' help lines, for a runtime's usage text.
std::string host_flags_help();

// --set's argument, KEY=VALUE: the key and the value (which may be empty, or hold '='). False for
// one with no '=' or an empty key.
bool parse_state_set(const std::string &arg, std::pair<std::string, std::string> &out);

// Write each --set value to its key under `prefix` (a key with a leading '/' is absolute), as a
// string the way a widget's text would be, in order.
void apply_state_sets(cvc::app &app, const std::string &prefix,
                      const std::vector<std::pair<std::string, std::string>> &sets);

// The --set entries for the views: those under `viewers.` (a camera's mode and pose, its track
// target, a HUD, the UI), relative or absolute. A host that draws a scene writes them again once
// the document has loaded: realizing the scene frames the main camera, which overwrites the pose
// (orbit.*, fly.*) --set wrote before the load.
std::vector<std::pair<std::string, std::string>>
view_state_sets(const std::vector<std::pair<std::string, std::string>> &sets);

// --exec-policy: write it to the app tree's state_exec.policy, which the app reads once, when it
// first builds its scheduler (app::exec_scheduler). So call it on a fresh app, before anything
// builds that: before AppRuntime::enable_net, register_quit or register_verb.
void apply_exec_policy(cvc::app &app, const HostOptions &o);

// For a document that declares no args: block: a note naming any of its arguments that is a
// general flag, which was probably meant for the runtime ("" when there is none).
std::string misplaced_flag_note(const std::string &runtime,
                                const std::vector<std::string> &doc_args);

} // namespace ariadne
} // namespace cvc

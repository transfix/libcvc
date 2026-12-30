/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The host side of proc-run (docs/roadmap/ARIADNE_STDIO.md 5.10, IO-9a; cvc/ariadne/proc_host.h):
// the --proc-* flags as the hosts parse them, what enable_proc turns on or refuses, the warnings
// and log lines in their exact words, and the verb itself, called from a script as cvc exec binds
// it and from a document's programs. The programs it runs are proc_echo, built beside it.

#include <chrono>
#include <cvc/ariadne/app_runtime.h>
#include <cvc/ariadne/ftxui_backend.h>
#include <cvc/ariadne/host_cli.h>
#include <cvc/ariadne/proc_host.h>
#include <cvc/ariadne/sandbox.h>       // sandbox_verb_allowed
#include <cvc/ariadne/script_engine.h> // a guest's activation (ScriptLane)
#include <cvc/core/app.h>
#include <cvc/core/process.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_host.h>
#include <cvc/state/state_exec/builtins.h>
#include <cvc/state/state_exec/scheduler.h>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h> // SetEnvironmentVariableW
#else
#include <csignal>
#endif

namespace {

namespace ari = cvc::ariadne;
namespace se = cvc::state_exec;
namespace pr = cvc::process;
namespace fs = std::filesystem;

// proc_echo, built beside this test, by the path a line names it with (forward slashes, so a DSL
// string holds it as it is).
std::string echo() {
#if defined(_WIN32)
  std::string s = pr::path_utf8(pr::self_path().parent_path() / "proc_echo.exe"); // UTF-8
  for (char &c : s)
    if (c == '\\')
      c = '/';
  return s;
#else
  return pr::path_utf8(pr::self_path().parent_path() / "proc_echo");
#endif
}

// A link to the folder `target` at `link`: a symbolic link on POSIX, a junction on Windows (which
// needs no privilege). False, and a failure of the test, where none can be made.
bool dir_link(const fs::path &link, const fs::path &target) {
#if defined(_WIN32)
  const std::wstring cmd =
      L"cmd /c mklink /J \"" + link.wstring() + L"\" \"" + target.wstring() + L"\" >NUL 2>&1";
  const bool made = _wsystem(cmd.c_str()) == 0;
#else
  std::error_code ec;
  fs::create_directory_symlink(target, link, ec);
  const bool made = !ec;
#endif
  if (!made)
    ADD_FAILURE() << "no link could be made at " << link.string();
  return made;
}

// A script's string for `s` (no quote or backslash in what these tests pass).
std::string q(const std::string &s) { return "\"" + s + "\""; }

// A host that turned programs on as `config` says, and a script env with proc-run bound, as cvc
// exec binds it: a scheduler whose async calls run inline.
struct Host {
  cvc::app app;
  se::scheduler sched;
  se::async_host host{&sched};
  se::environment_ptr env;
  std::string error;
  std::mutex m;
  std::vector<std::string> lines; // the event lines, with arguments
  std::shared_ptr<void> log;

  explicit Host(const ari::ProcHostConfig &config) {
    error = ari::enable_proc(app, config);
    env = se::environment::extend(se::builtins::make_default_environment());
    ari::bind_proc_verbs(app, env, host, "doc");
    log = ari::log_proc_events(
        app,
        [this](const std::string &l) {
          std::lock_guard<std::mutex> lock(m);
          lines.push_back(l);
        },
        /*with_args=*/true);
  }
  ~Host() { log.reset(); }

  // The script's value, or its error as "error: ...".
  std::string run(const std::string &script) {
    se::execute_options o;
    o.env = env;
    o.name = "t";
    const int pid = sched.execute(script, o);
    sched.run();
    if (const std::optional<se::value_t> r = sched.get_result(pid))
      return se::to_string(*r);
    return "error: " + sched.get_exit_error(pid).value_or("no result");
  }
  std::vector<std::string> taken() {
    std::lock_guard<std::mutex> lock(m);
    return lines;
  }
};

ari::ProcHostConfig allowing(std::vector<std::string> lines) {
  ari::ProcHostConfig c;
  c.allow = std::move(lines);
  return c;
}

// (proc-run ...) with what it raises caught: "<class>: <message>" or "ok".
std::string refusal(Host &h, const std::string &call) {
  return h.run("(try (begin " + call +
               " \"ok\")"
               " (catch (PermissionError e) (str-concat \"PermissionError: \" (get-attr e "
               "\"message\")))"
               " (catch (TypeError e) (str-concat \"TypeError: \" (get-attr e \"message\")))"
               " (catch (ValueError e) (str-concat \"ValueError: \" (get-attr e \"message\")))"
               " (catch (RuntimeError e) (str-concat \"RuntimeError: \" (get-attr e "
               "\"message\"))))");
}

bool has(const std::string &text, const std::string &part) {
  return text.find(part) != std::string::npos;
}

// ── the flags ──────────────────────────────────────────────────────────────────────────────────

TEST(ProcFlags, TheHostsTakeEveryProcFlag) {
  const char *argv[] = {"ari",
                        "run",
                        "--proc-allow",
                        "git status --short",
                        "--proc-allow=git log -n {int}",
                        "--proc-policy",
                        "tools.policy",
                        "--proc-env",
                        "LANG",
                        "--proc-env",
                        "TOOL_MODE=fast",
                        "--proc-allow-any",
                        "--proc-max-live",
                        "3",
                        "--proc-timeout",
                        "2.5",
                        "--proc-max-output",
                        "64KiB",
                        "--proc-channel-capacity",
                        "4KiB",
                        "--proc-kill-grace",
                        "1",
                        "--proc-rate",
                        "10",
                        "doc.ari",
                        "--proc-allow",
                        "theirs"};
  const ari::HostOptions o = ari::parse_host_args(static_cast<int>(std::size(argv)), argv);
  ASSERT_EQ(o.error, "");
  EXPECT_EQ(o.proc.allow, (std::vector<std::string>{"git status --short", "git log -n {int}"}));
  EXPECT_EQ(o.proc.policy_files, std::vector<std::string>{"tools.policy"});
  EXPECT_EQ(o.proc.env, (std::vector<std::string>{"LANG", "TOOL_MODE=fast"}));
  EXPECT_TRUE(o.proc.allow_any);
  EXPECT_TRUE(o.proc.enabled());
  EXPECT_EQ(o.proc.limits.max_live, 3);
  EXPECT_EQ(o.proc.limits.timeout, 2.5);
  EXPECT_EQ(o.proc.limits.max_output, 64u << 10);
  EXPECT_EQ(o.proc.limits.channel_capacity, 4u << 10);
  EXPECT_EQ(o.proc.limits.kill_grace, 1.0);
  EXPECT_EQ(o.proc.limits.rate, 10);
  // After the document, a flag is the document's.
  EXPECT_EQ(o.doc, "doc.ari");
  EXPECT_EQ(o.doc_args, (std::vector<std::string>{"--proc-allow", "theirs"}));
}

TEST(ProcFlags, ABadValueIsAUsageError) {
  const auto error = [](std::vector<const char *> args) {
    args.insert(args.begin(), {"ari", "run"});
    args.push_back("doc.ari");
    return ari::parse_host_args(static_cast<int>(args.size()), args.data()).error;
  };
  EXPECT_TRUE(has(error({"--proc-max-live", "many"}), "--proc-max-live: max-live takes"));
  EXPECT_TRUE(has(error({"--proc-max-live", "2.5"}), "whole number"));
  EXPECT_TRUE(has(error({"--proc-timeout", "0"}), "--proc-timeout"));
  EXPECT_TRUE(has(error({"--proc-max-output", "lots"}), "a size (512, 64KiB, 1MiB)"));
  EXPECT_TRUE(has(error({"--proc-env", "1BAD"}), "--proc-env is NAME or NAME=VALUE"));
  // An empty line: the parser refuses `--proc-allow=` itself, and apply_proc_flag "" for a caller
  // with its own parser (cvc exec).
  EXPECT_TRUE(has(error({"--proc-allow="}), "--proc-allow"));
  ari::ProcHostConfig c;
  EXPECT_TRUE(has(ari::apply_proc_flag(c, "--proc-allow", ""), "--proc-allow needs a line"));
  EXPECT_TRUE(c.allow.empty());
  EXPECT_EQ(error({"--proc-kill-grace", "0"}), "");
}

TEST(ProcFlags, OnlyAnAllowingFlagTurnsProgramsOn) {
  ari::ProcHostConfig c;
  c.env.push_back("LANG");
  c.limits.max_live = 2;
  EXPECT_FALSE(c.enabled());
  Host h(c);
  EXPECT_EQ(h.error, "");
  EXPECT_FALSE(ari::proc_host_status(h.app).enabled);
  EXPECT_EQ(h.env->bindings.count("proc-run"), 0u) << "nothing bound";
  EXPECT_TRUE(ari::proc_warnings(ari::proc_host_status(h.app), "ari", "d.ari").empty());
}

TEST(ProcFlags, EnableRefusesALineItCannotFix) {
  Host h(allowing({"no-such-program-cvc-proc-test --x"}));
  EXPECT_EQ(h.error.rfind("--proc-allow 'no-such-program-cvc-proc-test --x': ", 0), 0u) << h.error;
  EXPECT_FALSE(ari::proc_host_status(h.app).enabled) << "nothing is turned on";
  EXPECT_EQ(h.env->bindings.count("proc-run"), 0u);

  ari::ProcHostConfig c;
  c.policy_files.push_back((fs::temp_directory_path() / "no-such-cvc-proc.policy").string());
  cvc::app app;
  EXPECT_EQ(ari::enable_proc(app, c).rfind("--proc-policy: ", 0), 0u);
}

// ── the warnings and the log lines, in their exact words ──────────────────────────────────────

TEST(ProcWords, TheStartWarnings) {
  ari::ProcHostConfig c = allowing({echo() + " *", echo() + " print {word}"});
  c.allow_any = true;
  Host h(c);
  ASSERT_EQ(h.error, "");
  const ari::ProcHostStatus st = ari::proc_host_status(h.app);
  EXPECT_TRUE(st.enabled);
  EXPECT_TRUE(st.any);
  EXPECT_EQ(st.unbounded, 1u);
  EXPECT_EQ(ari::proc_warnings(st, "ari", "doc.ari"),
            (std::vector<std::string>{
                "ari: --proc-allow-any: doc.ari may run any program on this computer, with any "
                "arguments",
                "ari: --proc-allow '" + echo() + " *': doc.ari may run " + echo() +
                    " with any arguments"}));
  EXPECT_TRUE(ari::proc_allows_any(h.app));
  EXPECT_EQ(ari::proc_starts_line(st), "0 programs run, 0 through unbounded lines");
}

TEST(ProcWords, TheEventLines) {
  ari::ProcEvent e;
  e.kind = ari::ProcEvent::Kind::start;
  e.n = 3;
  e.path = "/usr/bin/git";
  e.scope = "ui.docs.ari";
  e.line = "git log -n {int}";
  e.args = {"log", "-n", "5"};
  e.pid = 4242;
  EXPECT_EQ(ari::proc_event_line(e, true),
            "proc:3 start /usr/bin/git (3 args) by ui.docs.ari pid 4242 via git log -n {int}")
      << "a bounded line's arguments are never logged";
  e.unbounded = true;
  e.line = "git *";
  e.args = {"a\x1b]2;x\x07", std::string(300, 'y')};
  const std::string line = ari::proc_event_line(e, true);
  EXPECT_EQ(line.rfind("proc:3 start /usr/bin/git (2 args) by ui.docs.ari pid 4242 via git * "
                       "args: \"a\\x1b]2;x\\x07\" \"",
                       0),
            0u)
      << line;
  EXPECT_TRUE(has(line, std::string(256, 'y') + "...\"")) << "cut at 256 bytes";
  EXPECT_EQ(ari::proc_event_line(e, false).find("args:"), std::string::npos) << "a local host";
  // A C1 control (U+009B, CSI, which a terminal acts on) and bytes that are not UTF-8 are escaped
  // as their bytes; other text outside ASCII is kept; a cut never splits a character.
  e.args = {"a\xc2\x9b"
            "2Jb",
            "\xff\xc3(", "caf\xc3\xa9 \\", "\xe2\x9c\x93" + std::string(255, 'z')};
  const std::string c1 = ari::proc_event_line(e, true);
  EXPECT_TRUE(has(c1, "\"a\\xc2\\x9b2Jb\" \"\\xff\\xc3(\" \"caf\xc3\xa9 \\\\\"")) << c1;
  EXPECT_TRUE(has(c1, "\"\xe2\x9c\x93" + std::string(253, 'z') + "...\"")) << c1;
  // A line or paragraph separator, a bidi override and a '"' (which would end the argument) are
  // escaped too, as are NEL, a lone 0x9b, an overlong '/' and a surrogate; a cut that would fall
  // inside a character falls before it.
  e.args = {"a\xe2\x80\xa8"
            "b\xe2\x80\xa9"
            "c\xe2\x80\xae"
            "d\"e",
            "\xc2\x85"
            "\x9b"
            "\xc0\xaf"
            "\xed\xa0\x80",
            std::string(254, 'z') + "\xe2\x9c\x93"};
  const std::string more = ari::proc_event_line(e, true);
  EXPECT_TRUE(has(more, "\"a\\xe2\\x80\\xa8b\\xe2\\x80\\xa9c\\xe2\\x80\\xaed\\x22e\"")) << more;
  EXPECT_TRUE(has(more, "\"\\xc2\\x85\\x9b\\xc0\\xaf\\xed\\xa0\\x80\"")) << more;
  EXPECT_TRUE(has(more, "\"" + std::string(254, 'z') + "...\"")) << more;

  ari::ProcEvent x;
  x.kind = ari::ProcEvent::Kind::exit;
  x.n = 3;
  x.code = 0;
  x.ms = 41.4;
  x.out_bytes = 120;
  x.err_bytes = 0;
  EXPECT_EQ(ari::proc_event_line(x, false), "proc:3 exit 0 after 41 ms (120 out, 0 err)");
  x.signal = "SIGKILL";
  x.timed_out = true;
  EXPECT_EQ(ari::proc_event_line(x, false),
            "proc:3 exit SIGKILL after 41 ms (120 out, 0 err, timed out)");

  ari::ProcEvent r;
  r.kind = ari::ProcEvent::Kind::refused;
  r.program = "rm\n";
  r.args.resize(2);
  r.scope = "ui.docs.ari";
  r.reason = "no line allows rm";
  EXPECT_EQ(ari::proc_event_line(r, true),
            "proc refused: rm\\x0a (2 args) by ui.docs.ari: no line allows rm");
}

// A host's log line for text a document gave it (arisrv's server-document warnings): one line, as
// an event line escapes it, so a client's text can't start a line of its own.
TEST(ProcWords, ALogLineIsOneLine) {
  EXPECT_EQ(ari::log_line_text("x: \"a\nb\"\r\n[arisrv] proc:41 exit 0"),
            "x: \\x22a\\x0ab\\x22\\x0d\\x0a[arisrv] proc:41 exit 0");
  EXPECT_EQ(ari::log_line_text("caf\xc3\xa9 \xe2\x80\xa8!"), "caf\xc3\xa9 \\xe2\\x80\\xa8!");
  EXPECT_EQ(ari::log_line_text(std::string(20, 'w'), 10), std::string(10, 'w') + "...");
}

TEST(ProcWords, TheVerbsARelayRefuses) {
  for (const char *n : {"proc-run", "proc-run-async", "proc-spawn", "proc-kill"})
    EXPECT_TRUE(ari::is_proc_verb(n)) << n;
  for (const char *n : {"proc", "proc-runner", "run-proc", "-async"})
    EXPECT_FALSE(ari::is_proc_verb(n)) << n;
}

// ── the verb ───────────────────────────────────────────────────────────────────────────────────

TEST(ProcRunVerb, AMatchingCallRunsAndAnswers) {
  Host h(allowing({echo() + " print {word}", echo() + " echo", echo() + " exit {int}"}));
  ASSERT_EQ(h.error, "");
  ASSERT_EQ(h.env->bindings.count("proc-run"), 1u);
  EXPECT_EQ(
      h.run("(let ((r (proc-run " + q(echo()) +
            " (list \"print\" \"hello\")))) (list (get-attr r \"code\") (get-attr r "
            "\"stdout\") (get-attr r \"stderr\") (get-attr r \"truncated\") (get-attr r "
            "\"signal\") (get-attr r \"timed_out\")))"),
      se::to_string(se::make_list({se::value_t(int64_t{0}), se::value_t("hello\n"), se::value_t(""),
                                   se::value_t(false), se::value_t(), se::value_t(false)})));
  EXPECT_EQ(h.run("(get-attr (proc-run " + q(echo()) +
                  " (list \"echo\") (dict \"stdin\" \"abc\")) \"stdout\")"),
            "\"abc\"");
  EXPECT_EQ(h.run("(get-attr (proc-run " + q(echo()) + " (list \"exit\" \"3\")) \"code\")"), "3");
  // The log: each start (its line, not its arguments) and each exit.
  const std::vector<std::string> lines = h.taken();
  ASSERT_EQ(lines.size(), 6u);
  EXPECT_EQ(lines[0].rfind("proc:1 start ", 0), 0u) << lines[0];
  EXPECT_TRUE(has(lines[0], "(2 args) by doc pid ")) << lines[0];
  EXPECT_TRUE(has(lines[0], " via " + echo() + " print {word}")) << lines[0];
  EXPECT_FALSE(has(lines[0], "hello")) << "a bounded start's arguments stay out of the log";
  EXPECT_EQ(lines[1].rfind("proc:1 exit 0 after ", 0), 0u) << lines[1];
  EXPECT_TRUE(has(lines[1], "(6 out, 0 err)")) << lines[1];
  EXPECT_EQ(lines[5].rfind("proc:3 exit 3 after ", 0), 0u) << lines[5];
  const ari::ProcHostStatus st = ari::proc_host_status(h.app);
  EXPECT_EQ(st.starts, 3u);
  EXPECT_EQ(st.unbounded_starts, 0u);
}

TEST(ProcRunVerb, WhatNoLineAllowsIsRefusedBeforeAnythingStarts) {
  Host h(allowing({echo() + " print {word}"}));
  ASSERT_EQ(h.error, "");
  EXPECT_TRUE(has(refusal(h, "(proc-run " + q(echo()) + " (list \"print\" \"-x\"))"),
                  "PermissionError: proc-run: "));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + q(echo()) + " (list \"print\" \"a\" \"b\"))"),
                  "PermissionError: "));
  EXPECT_TRUE(
      has(refusal(h, "(proc-run \"proc_echo\" (list \"print\" \"a\"))"), "PermissionError: "))
      << "named as the line writes it, or not at all";
  EXPECT_TRUE(has(refusal(h, "(proc-run \"sh\" (list \"-c\" \"echo hi\"))"), "PermissionError: "));
  EXPECT_EQ(ari::proc_host_status(h.app).starts, 0u);
  const std::vector<std::string> lines = h.taken();
  ASSERT_EQ(lines.size(), 4u);
  EXPECT_EQ(lines[3].rfind("proc refused: sh (2 args) by doc: ", 0), 0u) << lines[3];
}

TEST(ProcRunVerb, ArgumentsAndOptionsAreChecked) {
  Host h(allowing({echo() + " print {word}"}));
  ASSERT_EQ(h.error, "");
  const std::string p = q(echo());
  EXPECT_TRUE(has(refusal(h, "(proc-run)"), "TypeError: "));
  EXPECT_TRUE(has(refusal(h, "(proc-run 5)"), "TypeError: "));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " \"print hi\")"), "TypeError: proc-run: ARGS"));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " (list \"print\" 7))"),
                  "TypeError: proc-run: argument 2 is"));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " (list \"print\" \"a\") (dict \"shell\" #t))"),
                  "ValueError: proc-run: 'shell' is not an option"));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " (list \"print\" \"a\") (dict \"timeout\" -1))"),
                  "ValueError: "));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " (list \"print\" \"a\") (dict \"env\" 3))"),
                  "TypeError: "));
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " (list \"print\" \"a\") (dict \"cwd\" \"../x\"))"),
                  "PermissionError: proc-run: " + echo() + ": cwd: "));
  // 257 arguments, past the bound, before any line is read.
  std::string many = "(list";
  for (int i = 0; i < 257; ++i)
    many += " \"a\"";
  EXPECT_TRUE(
      has(refusal(h, "(proc-run " + p + " " + many + "))"), "ValueError: proc-run: 257 arguments"));
  EXPECT_EQ(ari::proc_host_status(h.app).starts, 0u);
}

TEST(ProcRunVerb, BinaryOutputIsBytesAndTextIsMadeUtf8) {
  Host h(allowing({echo() + " print {text}"}));
  ASSERT_EQ(h.error, "");
  EXPECT_EQ(h.run("(is-string (get-attr (proc-run " + q(echo()) +
                  " (list \"print\" \"x\") (dict \"binary\" #t)) \"stdout\"))"),
            "#f");
  EXPECT_EQ(h.run("(get-attr (proc-run " + q(echo()) +
                  " (list \"print\" \"\xC3\xA9t\xC3\xA9\")) "
                  "\"stdout\")"),
            "\"\xC3\xA9t\xC3\xA9\n\"");
}

TEST(ProcRunVerb, ATimeoutStopsTheProgram) {
  // The call's 0.3 s, not the host's 60: it returns well before the host's would stop it, with
  // room for a slow start (a sanitizer build on a busy runner).
  ari::ProcHostConfig c = allowing({echo() + " sleep {int}"});
  c.limits.timeout = 60;
  Host h(c);
  ASSERT_EQ(h.error, "");
  const auto t0 = std::chrono::steady_clock::now();
  EXPECT_EQ(h.run("(let ((r (proc-run " + q(echo()) +
                  " (list \"sleep\" \"60000\") (dict \"timeout\" 0.3)))) (list (get-attr r "
                  "\"timed_out\") (get-attr r \"code\") (is-null (get-attr r \"signal\"))))"),
            "(#t nil #f)");
  EXPECT_LT(std::chrono::steady_clock::now() - t0, std::chrono::seconds(20));
  // A call asks for less than the host's timeout, never more.
  ari::ProcHostConfig short_one = allowing({echo() + " sleep {int}"});
  short_one.limits.timeout = 0.3;
  Host s(short_one);
  ASSERT_EQ(s.error, "");
  EXPECT_EQ(s.run("(get-attr (proc-run " + q(echo()) +
                  " (list \"sleep\" \"20000\") (dict \"timeout\" 60)) \"timed_out\")"),
            "#t");
}

TEST(ProcRunVerb, TheEnvironmentIsTheHostsAndACallOnlyNarrowsIt) {
  ari::ProcHostConfig c = allowing({echo() + " env {word}"});
  c.env = {"CVC_PROC_HOST_TEST=from-the-host"};
  Host h(c);
  ASSERT_EQ(h.error, "");
  const std::string p = q(echo());
  EXPECT_EQ(
      h.run("(get-attr (proc-run " + p + " (list \"env\" \"CVC_PROC_HOST_TEST\")) \"stdout\")"),
      "\"from-the-host\n\"");
  EXPECT_EQ(h.run("(get-attr (proc-run " + p +
                  " (list \"env\" \"CVC_PROC_HOST_TEST\") (dict \"env\" (list \"PATH\"))) "
                  "\"stdout\")"),
            "\"<unset>\n\"");
  EXPECT_TRUE(has(refusal(h, "(proc-run " + p +
                                 " (list \"env\" \"PATH\") (dict \"env\" (list \"NOT_PASSED\")))"),
                  "ValueError: proc-run: env: "));
}

// A {path} with literal text before it is checked from each place in that text: `out_{path}` names
// a file whose first folder starts with out_, `--out={path}` one after the option.
TEST(ProcRunVerb, APathIsCheckedFromEachPlaceInItsText) {
  const fs::path here = fs::current_path() / "cvc_proc_host_paths";
  const fs::path outside = fs::temp_directory_path() / "cvc_proc_host_outside";
  std::error_code ec;
  fs::remove_all(here, ec);
  fs::create_directories(here);
  fs::create_directories(outside);
  Host h(allowing({echo() + " argv out_{path}", echo() + " argv --out={path}"}));
  ASSERT_EQ(h.error, "");
  const std::string p = q(echo());
  const std::string in = " (dict \"cwd\" \"cvc_proc_host_paths\"))";
  EXPECT_EQ(refusal(h, "(proc-run " + p + " (list \"argv\" \"out_a.png\")" + in), "\"ok\"");
  EXPECT_EQ(refusal(h, "(proc-run " + p + " (list \"argv\" \"--out=a.png\")" + in), "\"ok\"");
  // out_x alone leads out, and x beside it is a plain folder: the argument is checked as the
  // program reads it ('out_x/y.png'), not only from where {path} starts ('x/y.png').
  fs::create_directories(here / "x");
  if (dir_link(here / "out_x", outside)) {
    const std::string why = refusal(h, "(proc-run " + p + " (list \"argv\" \"out_x/y.png\")" + in);
    EXPECT_TRUE(has(why, "PermissionError: ") && has(why, "'out_x/y.png'")) << why;
  }
  // A cwd written with '/', '.' and doubled or trailing separators: each {path} is checked from
  // the folder it names, as the program opens it there.
  for (const char *cwd :
       {"cvc_proc_host_paths/x", "./cvc_proc_host_paths/x", "cvc_proc_host_paths//x",
        "cvc_proc_host_paths/x/", "cvc_proc_host_paths/./x"})
    EXPECT_EQ(refusal(h, "(proc-run " + p + " (list \"argv\" \"out_a.png\") (dict \"cwd\" \"" +
                             cwd + "\"))"),
              "\"ok\"")
        << cwd;
  fs::remove_all(here / "x", ec);
  if (dir_link(here / "x", outside)) // now x leads out
    EXPECT_TRUE(has(refusal(h, "(proc-run " + p + " (list \"argv\" \"--out=x/y.png\")" + in),
                    "PermissionError: "));
#if defined(_WIN32)
  // A cwd component with ':': "o::$INDEX_ALLOCATION" is a stream of o, which opens where o leads.
  if (dir_link(here / "o", outside)) {
    const std::string why = refusal(h, "(proc-run " + p +
                                           " (list \"argv\" \"out_a.png\") (dict \"cwd\" "
                                           "\"cvc_proc_host_paths/o::$INDEX_ALLOCATION\"))");
    EXPECT_TRUE(has(why, "PermissionError: ") && has(why, "cwd: ") && has(why, "holds ':'")) << why;
  }
  fs::remove(here / "o", ec);
#endif
  fs::remove(here / "out_x", ec);
  fs::remove(here / "x", ec);
  fs::remove_all(here, ec);
  fs::remove_all(outside, ec);
}

#if defined(_WIN32)
// A character a program with a C main() would read as ASCII punctuation (U+FF0D as '-') is
// refused where a line bounds the arguments: the line's promise is about what the program reads.
TEST(ProcRunVerb, ABestFitCharacterIsRefused) {
  Host h(allowing({echo() + " argv {text}"}));
  ASSERT_EQ(h.error, "");
  const std::string minus = "\xef\xbc\x8d\xef\xbc\x8doutput=x"; // U+FF0D U+FF0D
  const std::string got =
      refusal(h, "(proc-run " + q(echo()) + " (list \"argv\" " + q(minus) + "))");
  if (pr::best_fit_ascii(minus) != 0)
    EXPECT_TRUE(has(got, "PermissionError: ") && has(got, "U+FF0D")) << got;
  else
    EXPECT_EQ(got, "\"ok\"");
  EXPECT_EQ(refusal(h, "(proc-run " + q(echo()) + " (list \"argv\" \"caf\xc3\xa9\"))"), "\"ok\"");
}

// The host's environment is read wide and a cwd is UTF-8: text outside the ANSI code page arrives
// as it is.
TEST(ProcRunVerb, NonAsciiEnvironmentAndFolderArriveAsTheyAre) {
  ASSERT_TRUE(SetEnvironmentVariableW(L"CVC_PROC_U", L"caf\u00e9 \u65e5\u672c"));
  ari::ProcHostConfig c = allowing({echo() + " env {word}", echo() + " cwd"});
  c.env = {"CVC_PROC_U"};
  Host h(c);
  SetEnvironmentVariableW(L"CVC_PROC_U", nullptr);
  ASSERT_EQ(h.error, "");
  const std::string p = q(echo());
  EXPECT_EQ(h.run("(get-attr (proc-run " + p + " (list \"env\" \"CVC_PROC_U\")) \"stdout\")"),
            "\"caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac\n\"");
  const std::string name = "cvc_proc_\xc3\xa9\xe6\x97\xa5";
  const fs::path dir = fs::current_path() / pr::utf8_path(name);
  fs::create_directories(dir);
  const std::string out = h.run("(get-attr (proc-run " + p + " (list \"cwd\") (dict \"cwd\" " +
                                q(name) + ")) \"stdout\")");
  EXPECT_TRUE(has(out, name)) << out;
  std::error_code ec;
  fs::remove_all(dir, ec);
}
#else
// A host that ignores SIGCHLD loses its programs' exit status: proc-run says so, after the exit
// line, rather than read a clean 0.
TEST(ProcRunVerb, ALostExitStatusIsAnError) {
  Host h(allowing({echo() + " print {word}"}));
  ASSERT_EQ(h.error, "");
  struct sigaction ign = {};
  struct sigaction old = {};
  ign.sa_handler = SIG_IGN;
  sigemptyset(&ign.sa_mask);
  ASSERT_EQ(sigaction(SIGCHLD, &ign, &old), 0);
  const std::string got = refusal(h, "(proc-run " + q(echo()) + " (list \"print\" \"x\"))");
  sigaction(SIGCHLD, &old, nullptr);
  EXPECT_TRUE(has(got, "RuntimeError: ") && has(got, "exit status was lost")) << got;
  const std::vector<std::string> lines = h.taken();
  ASSERT_EQ(lines.size(), 2u);
  EXPECT_EQ(lines[1].rfind("proc:1 exit -1 after ", 0), 0u) << lines[1];
}
#endif

TEST(ProcRunVerb, TheRateBoundsHowManyStart) {
  ari::ProcHostConfig c = allowing({echo() + " print {word}"});
  c.limits.rate = 2;
  Host h(c);
  ASSERT_EQ(h.error, "");
  const std::string call = "(proc-run " + q(echo()) + " (list \"print\" \"a\"))";
  EXPECT_EQ(refusal(h, call), "\"ok\"");
  EXPECT_EQ(refusal(h, call), "\"ok\"");
  EXPECT_TRUE(has(refusal(h, call), "RuntimeError: proc-run: " + echo() +
                                        ": 2 programs started for this document in the last "
                                        "minute (--proc-rate)"));
  EXPECT_EQ(ari::proc_host_status(h.app).starts, 2u);
}

TEST(ProcRunVerb, AllowAnyRunsAnyProgramAndCountsIt) {
  ari::ProcHostConfig c;
  c.allow_any = true;
  Host h(c);
  ASSERT_EQ(h.error, "");
  EXPECT_EQ(h.run("(get-attr (proc-run " + q(echo()) +
                  " (list \"print\" \"-anything\")) "
                  "\"stdout\")"),
            "\"-anything\n\"");
  EXPECT_TRUE(has(refusal(h, "(proc-run \"no-such-program-cvc-proc-test\" (list))"),
                  "PermissionError: proc-run: no-such-program-cvc-proc-test: not found on PATH"));
  const ari::ProcHostStatus st = ari::proc_host_status(h.app);
  EXPECT_EQ(st.starts, 1u);
  EXPECT_EQ(st.unbounded_starts, 1u);
  EXPECT_EQ(ari::proc_starts_line(st), "1 program run, 1 through unbounded lines");
  const std::vector<std::string> lines = h.taken();
  ASSERT_FALSE(lines.empty());
  EXPECT_TRUE(has(lines[0], " via --proc-allow-any args: \"print\" \"-anything\"")) << lines[0];
}

TEST(ProcRunVerb, DisablingRefusesWhatWasBound) {
  Host h(allowing({echo() + " print {word}"}));
  ASSERT_EQ(h.error, "");
  ari::disable_proc(h.app);
  EXPECT_TRUE(has(refusal(h, "(proc-run " + q(echo()) + " (list \"print\" \"a\"))"),
                  "RuntimeError: proc-run: the host has turned programs off"));
}

// ── a document's programs ──────────────────────────────────────────────────────────────────────

fs::path write_doc(const std::string &name, const std::string &text) {
  const fs::path dir = fs::temp_directory_path() / "cvc_proc_host_test";
  fs::create_directories(dir);
  const fs::path p = dir / name;
  std::ofstream(p) << text;
  return p;
}

// Drain `art` until `done` holds or 30 s pass (it returns as soon as `done` holds; the rest is
// room for a sanitizer build on a busy runner).
template <class F> bool drain_until(ari::AppRuntime &art, F done) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (std::chrono::steady_clock::now() < until) {
    art.drain();
    if (done())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  return false;
}

TEST(ProcRunDocument, TheOutermostDocumentHasProcRunAndRunsIt) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  ari::ProcHostConfig c = allowing({echo() + " print {word}"});
  ASSERT_EQ(ari::enable_proc(app, c), "");
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.p");
  art.set_backend(be);
  EXPECT_TRUE(art.runtime().has("proc-run"));
  EXPECT_FALSE(art.runtime().has("proc.any"));
  const fs::path doc = write_doc(
      "outermost.ari", "meta: {min_libcvc: 3.4.0}\n"
                       "root:\n  - text: hi\n"
                       "init: (state-set \"t.out\" \"\")\n"
                       "on_tick: |\n"
                       "  (if (= (state-get \"t.out\") \"\")\n"
                       "    (state-set \"t.out\" (str-concat (if (has? \"proc-run\") \"has \" "
                       "\"none \") (get-attr (proc-run " +
                           q(echo()) + " (list \"print\" \"ran\")) \"stdout\"))))\n");
  art.load(doc.string());
  cvc::state &tree = cvc::state::instance(app);
  ASSERT_TRUE(drain_until(art, [&] { return !tree("ui.docs.p.t.out").value().empty(); }))
      << "warnings: " << (art.take_warnings().empty() ? "none" : "some");
  EXPECT_EQ(tree("ui.docs.p.t.out").value(), "has ran\n");
}

// A guest's engine, which loads nothing, and an activation that runs `body` at each slice.
class GuestEngine : public ari::ScriptEngine {
public:
  std::string language() const override { return "proc-test-guest"; }
  void load_block(const ari::ScriptBlock &, ari::ScriptLane &,
                  std::vector<std::string> &) override {}
};
class GuestActivation : public ari::ScriptActivation {
public:
  explicit GuestActivation(std::function<void(ari::ScriptSlice &, int)> body)
      : body_(std::move(body)) {}
  void step(ari::ScriptSlice &s) override { body_(s, n_++); }

private:
  std::function<void(ari::ScriptSlice &, int)> body_;
  int n_ = 0;
};

// `s` as a DSL string literal.
std::string dsl_string(const std::string &s) {
  std::string out = "\"";
  for (char c : s) {
    if (c == '"' || c == '\\')
      out += '\\';
    out += c;
  }
  return out + "\"";
}

// ARIADNE_STDIO.md 5.10: a guest never runs programs, nor does a child it spawns, though the
// document's own programs and their children have proc-run: the guest's process is marked
// (LaneProcess::no_programs) and spawn passes the mark on.
TEST(ProcRunDocument, AGuestAndItsChildrenHaveNone) {
  cvc::app app;
  ASSERT_EQ(ari::enable_proc(app, allowing({echo() + " print {word}"})), "");
  ari::AppRuntime art(app, "ui.g");
  ari::ScriptLane &lane = art.use_script_engine(std::make_shared<GuestEngine>());
  const auto child = [](const std::string &key) {
    return "(state-set " + q(key) +
           " (str-concat (if (has? \"proc-run\") \"has \" \"none \") (try (get-attr (proc-run " +
           q(echo()) + " (list \"print\" \"ran\")) \"stdout\") (catch (e) \"unbound\"))))";
  };
  cvc::state &tree = cvc::state::instance(app);
  art.run_program("(spawn " + dsl_string(child("t.program")) + ")");
  ASSERT_TRUE(drain_until(art, [&] { return !tree("ui.g.t.program").value().empty(); }));
  EXPECT_EQ(tree("ui.g.t.program").value(), "has ran\n") << "the document's own child";

  std::string guest_has = "unset";
  bool ended = false;
  auto a = std::make_shared<GuestActivation>([&](ari::ScriptSlice &s, int n) {
    if (n == 0) {
      s.call("has?", {se::value_t(std::string("proc-run"))});
    } else if (n == 1) {
      const bool *b = std::get_if<bool>(&s.reply().v);
      guest_has = s.failed() ? s.error() : !b ? se::to_string(s.reply()) : *b ? "true" : "false";
      s.call("spawn", {se::value_t(child("t.guest"))});
    } else if (n == 2) {
      s.call("spawn-isolated", {se::value_t(child("t.isolated"))});
    } else if (n == 3) { // a child's child
      s.call("spawn", {se::value_t("(spawn " + dsl_string(child("t.grand")) + ")")});
    } else {
      s.finish();
    }
  });
  ari::ActivationOptions opt;
  opt.on_done = [&](const ari::ActivationOutcome &) { ended = true; };
  lane.start(a, std::move(opt));
  ASSERT_TRUE(drain_until(art, [&] {
    return ended && !tree("ui.g.t.guest").value().empty() &&
           !tree("ui.g.t.isolated").value().empty() && !tree("ui.g.t.grand").value().empty();
  }));
  EXPECT_EQ(guest_has, "false");
  EXPECT_EQ(tree("ui.g.t.guest").value(), "none unbound") << "a guest's child";
  EXPECT_EQ(tree("ui.g.t.isolated").value(), "none unbound") << "its spawn-isolated child";
  EXPECT_EQ(tree("ui.g.t.grand").value(), "none unbound") << "its child's child";
  EXPECT_EQ(ari::proc_host_status(app).starts, 1u) << "only the document's child ran it";
}

// A document it loads (load:) has none, even from a host that allows programs: a mount's grant is
// IO-9a's next part. Its (has? "proc-run") is false and a call is an unbound name.
TEST(ProcRunDocument, AMountedDocumentHasNone) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  ari::ProcHostConfig c = allowing({echo() + " print {word}"});
  c.allow_any = true;
  ASSERT_EQ(ari::enable_proc(app, c), "");
  write_doc("mounted_sub.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "root:\n  - text: sub\n"
            "init: (state-set \"t.out\" \"\")\n"
            "on_tick: |\n"
            "  (if (= (state-get \"t.out\") \"\")\n"
            "    (state-set \"t.out\" (str-concat (if (has? \"proc-run\") \"has \" \"none \")\n"
            "      (if (has? \"proc.any\") \"any \" \"\")\n"
            "      (try (begin (proc-run " +
                q(echo()) +
                " (list \"print\" \"ran\")) \"ran\") (catch (Exception e) \"refused\")))))\n");
  const fs::path doc = write_doc("mounted_parent.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                       "root:\n"
                                                       "  - load: mounted_sub.ari\n"
                                                       "    as: sub\n");
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.m");
  art.set_backend(be);
  art.load(doc.string());
  EXPECT_TRUE(art.runtime().has("proc-run")) << "the outermost document has it";
  cvc::state &tree = cvc::state::instance(app);
  const std::string key = "ui.docs.m.includes.sub.t.out";
  // A module's on_tick: starts the first frame its mount is drawn (ARIADNE.md §2.3): render too.
  const bool done = drain_until(art, [&] {
    art.runtime().render();
    return !tree(key).value().empty();
  });
  std::string warned;
  for (const std::string &w : art.take_warnings())
    warned += w + "\n";
  ASSERT_TRUE(done) << "warnings:\n" << warned;
  EXPECT_EQ(tree(key).value(), "none refused");
  EXPECT_EQ(ari::proc_host_status(app).starts, 0u);
}

// A repeated load:'s instances are no mount the runtime registered, so what they hold can't be
// read: they get no proc-run, not the outermost document's (every line, --proc-allow-any), even
// when the host allows programs. Their (has? "proc-run") and (has? "proc.any") are false.
TEST(ProcRunDocument, ARepeatedLoadsInstancesHaveNone) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  if (!ari::FtxuiBackend::available())
    GTEST_SKIP() << "built without FTXUI: a repeated mount's instances are made as it is drawn";
  cvc::app app;
  ari::ProcHostConfig c = allowing({echo() + " print {word}"});
  c.allow_any = true;
  ASSERT_EQ(ari::enable_proc(app, c), "");
  write_doc("repeated_sub.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "root:\n  - text: sub\n"
            "init: (state-set \"t.out\" \"\")\n"
            "on_tick: |\n"
            "  (if (= (state-get \"t.out\") \"\")\n"
            "    (state-set \"t.out\" (str-concat (if (has? \"proc-run\") \"has \" \"none \")\n"
            "      (if (has? \"proc.any\") \"any \" \"\")\n"
            "      (try (begin (proc-run " +
                q(echo()) +
                " (list \"print\" \"ran\")) \"ran\") (catch (Exception e) \"refused\")))))\n");
  const fs::path doc = write_doc("repeated_parent.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                        "root:\n"
                                                        "  - load: repeated_sub.ari\n"
                                                        "    as: p\n"
                                                        "    repeat: 2\n"
                                                        "    grants: []\n");
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.rp");
  art.set_backend(be);
  art.load(doc.string());
  EXPECT_TRUE(art.runtime().has("proc-run")) << "the outermost document has it";
  cvc::state &tree = cvc::state::instance(app);
  const std::string k0 = "ui.docs.rp.includes.p.0.t.out", k1 = "ui.docs.rp.includes.p.1.t.out";
  const bool done = drain_until(art, [&] {
    be.render_to_string(art.runtime(), 80, 24); // the instances are made as it is drawn
    return !tree(k0).value().empty() && !tree(k1).value().empty();
  });
  std::string warned;
  for (const std::string &w : art.take_warnings())
    warned += w + "\n";
  ASSERT_TRUE(done) << "warnings:\n" << warned;
  EXPECT_EQ(tree(k0).value(), "none refused");
  EXPECT_EQ(tree(k1).value(), "none refused");
  EXPECT_EQ(ari::proc_host_status(app).starts, 0u);
}

// A document it loads that asks for proc.run and is granted a line runs that line, and nothing
// else: not another of the host's lines, not through --proc-allow-any, which is the outermost
// document's alone. Its start is logged with its own scope.
TEST(ProcRunDocument, AMountGrantedALineRunsThatLineAlone) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  ari::ProcHostConfig c = allowing({echo() + " print {word}", echo() + " exit {int}"});
  c.allow_any = true;
  ASSERT_EQ(ari::enable_proc(app, c), "");
  std::vector<std::string> logged;
  std::mutex logged_m;
  const std::shared_ptr<void> log = ari::log_proc_events(app, [&](const std::string &line) {
    std::lock_guard<std::mutex> lock(logged_m);
    logged.push_back(line);
  });
  const std::string line = echo() + " print {word}";
  write_doc("granted_sub.ari",
            "meta: {min_libcvc: 3.4.0}\n"
            "requires:\n  - {name: proc.run, programs: [\"" +
                line +
                "\"]}\n"
                "root:\n  - text: sub\n"
                "init: (state-set \"t.out\" \"\")\n"
                "on_tick: |\n"
                "  (if (= (state-get \"t.out\") \"\")\n"
                "    (state-set \"t.out\" (str-concat (if (has? \"proc-run\") \"has \" \"none \")\n"
                "      (if (has? \"proc.run\") \"granted \" \"\") (if (has? \"proc.any\") \"any \" "
                "\"\")\n"
                "      (try (get-attr (proc-run " +
                q(echo()) +
                " (list \"print\" \"ran\")) \"stdout\")\n"
                "        (catch (Exception e) \"refused \"))\n"
                "      (try (begin (proc-run " +
                q(echo()) +
                " (list \"exit\" \"3\")) \"exited\")\n"
                "        (catch (PermissionError e) \"refused\")))))\n");
  const fs::path doc = write_doc("granted_parent.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                       "root:\n"
                                                       "  - load: granted_sub.ari\n"
                                                       "    as: sub\n"
                                                       "    grants: [{proc.run: [\"" +
                                                           line + "\"]}]\n");
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.g");
  art.set_backend(be);
  art.load(doc.string());
  cvc::state &tree = cvc::state::instance(app);
  const std::string key = "ui.docs.g.includes.sub.t.out";
  const bool done = drain_until(art, [&] {
    art.runtime().render(); // a module's on_tick: starts when its mount is first drawn
    return !tree(key).value().empty();
  });
  std::string warned;
  for (const std::string &w : art.take_warnings())
    warned += w + "\n";
  ASSERT_TRUE(done) << "warnings:\n" << warned;
  EXPECT_EQ(tree(key).value(), "has granted ran\nrefused");
  EXPECT_EQ(ari::proc_host_status(app).starts, 1u);
  ASSERT_TRUE(drain_until(art, [&] {
    std::lock_guard<std::mutex> lock(logged_m);
    return logged.size() >= 2;
  }));
  std::lock_guard<std::mutex> lock(logged_m);
  EXPECT_TRUE(has(logged[0], "by ui.docs.g.includes.sub")) << logged[0];
  EXPECT_TRUE(has(logged[0], "via " + line)) << logged[0];
}

// A mount that requires a line its grant does not cover is refused, naming the line.
TEST(ProcRunDocument, AMountRequiringALineItIsNotGrantedIsRefused) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  ASSERT_EQ(ari::enable_proc(app, allowing({echo() + " print {word}", echo() + " exit {int}"})),
            "");
  const std::string asked = echo() + " exit {int}";
  write_doc("refused_sub.ari", "meta: {min_libcvc: 3.4.0}\n"
                               "requires:\n  - {name: proc.run, programs: [\"" +
                                   asked +
                                   "\"]}\n"
                                   "root:\n  - text: sub\n");
  const fs::path doc = write_doc("refused_parent.ari", "meta: {min_libcvc: 3.4.0}\n"
                                                       "root:\n"
                                                       "  - load: refused_sub.ari\n"
                                                       "    as: sub\n"
                                                       "    grants: [{proc.run: [\"" +
                                                           echo() + " print {word}\"]}]\n");
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.r");
  art.set_backend(be);
  try {
    art.load(doc.string());
    ADD_FAILURE() << "the load went through";
  } catch (const std::exception &e) {
    EXPECT_TRUE(has(e.what(), "it requires what it is not granted: proc.run " + asked)) << e.what();
  }
}

// A sandboxed principal is never let through to proc-* by name, even when a shell entry's verbs:
// names it (5.10: a grant by name alone grants nothing); a local one is.
TEST(ProcRunDocument, ASandboxIsNeverGrantedItByName) {
  ari::ScopePrincipal who;
  who.principal = "file:/apps/x";
  who.host_verbs = {"proc-run", "proc-spawn", "proc-kill", "clipboard-set"};
  for (const char *v : {"proc-run", "proc-run-async", "proc-spawn", "proc-kill"})
    EXPECT_FALSE(ari::sandbox_verb_allowed(who, v)) << v;
  EXPECT_TRUE(ari::sandbox_verb_allowed(who, "clipboard-set")) << "other verbs still by name";
  EXPECT_TRUE(ari::sandbox_verb_allowed(ari::ScopePrincipal{}, "proc-run")) << "local";
}

TEST(ProcRunDocument, WithoutAFlagThereIsNoProcRun) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.n");
  art.set_backend(be);
  EXPECT_FALSE(art.runtime().has("proc-run"));
  EXPECT_FALSE(art.runtime().has("proc.any"));
}

TEST(ProcRunDocument, AllowAnyIsAToken) {
  if (!ari::AppRuntime::have_yaml())
    GTEST_SKIP() << "built without yaml-cpp";
  cvc::app app;
  ari::ProcHostConfig c;
  c.allow_any = true;
  ASSERT_EQ(ari::enable_proc(app, c), "");
  ari::FtxuiBackend be;
  ari::AppRuntime art(app, "ui.docs.a");
  art.set_backend(be);
  EXPECT_TRUE(art.runtime().has("proc-run"));
  EXPECT_TRUE(art.runtime().has("proc.any"));
  EXPECT_TRUE(art.runtime().has_in_init("proc.any"));
}

// ── arisrv's forms (ARIADNE_STDIO.md 5.10, IO-P3) ───────────────────────────────────────────────

TEST(ProcServer, TheStartWarningsInArisrvsWords) {
  ari::ProcHostStatus s;
  EXPECT_TRUE(ari::proc_server_warnings(s, "/srv/doc.ari").empty()) << "programs off";
  s.enabled = true;
  s.lines = {"git status --short"};
  EXPECT_TRUE(ari::proc_server_warnings(s, "/srv/doc.ari").empty()) << "bounded lines alone";
  s.any = true;
  s.lines.push_back("tool *");
  s.unbounded = 1;
  s.unbounded_programs = {"tool"};
  EXPECT_EQ(ari::proc_server_warnings(s, "/srv/doc.ari"),
            (std::vector<std::string>{
                "WARNING: --proc-allow-any: the server document /srv/doc.ari may run any program "
                "on this host, with any arguments; text that clients send can reach them unchecked",
                "WARNING: --proc-allow 'tool *': the server document /srv/doc.ari may run tool "
                "with any arguments; text that clients send can reach them unchecked"}));
}

TEST(ProcServer, TheRelayUpField) {
  ari::ProcHostStatus s;
  EXPECT_EQ(ari::proc_relay_field(s), "programs=off");
  s.enabled = true;
  s.lines = {"git status --short"};
  EXPECT_EQ(ari::proc_relay_field(s), "programs=1 line");
  s.lines.push_back("git log -n {int}");
  EXPECT_EQ(ari::proc_relay_field(s), "programs=2 lines");
  s.lines.push_back("tool *");
  s.unbounded = 1;
  EXPECT_EQ(ari::proc_relay_field(s), "programs=3 lines, 1 unbounded");
  s.any = true;
  EXPECT_EQ(ari::proc_relay_field(s), "programs=any");
}

// At most N refusal lines a second; the rest are counted, and the count is said before the next
// refusal line or when the log ends. The calls here all fall in one second unless the machine
// stalls, which the count still adds up across.
TEST(ProcServer, RefusalLinesAreCappedEachSecond) {
  Host h(allowing({echo() + " print {word}"}));
  ASSERT_EQ(h.error, "");
  std::vector<std::string> lines;
  std::mutex m;
  h.log.reset();
  h.log = ari::log_proc_events(
      h.app,
      [&](const std::string &l) {
        std::lock_guard<std::mutex> lock(m);
        lines.push_back(l);
      },
      /*with_args=*/true, /*refusals_per_second=*/2);
  const auto t0 = std::chrono::steady_clock::now();
  for (int i = 0; i < 5; ++i)
    EXPECT_TRUE(
        has(refusal(h, "(proc-run " + q(echo()) + " (list \"exit\" \"1\"))"), "PermissionError"));
  const bool one_second = std::chrono::steady_clock::now() - t0 < std::chrono::milliseconds(900);
  h.log.reset(); // the count still owed is written now
  std::size_t logged = 0, counted = 0;
  for (const std::string &l : lines) {
    unsigned n = 0;
    if (std::sscanf(l.c_str(), "proc refused: %u more not logged (at most 2 a second)", &n) == 1)
      counted += n;
    else if (has(l, "proc refused: "))
      ++logged;
  }
  EXPECT_EQ(logged + counted, 5u);
  if (one_second) {
    EXPECT_EQ(logged, 2u);
    ASSERT_FALSE(lines.empty());
    EXPECT_EQ(lines.back(), "proc refused: 3 more not logged (at most 2 a second)");
  }
  const std::size_t before = lines.size();
  EXPECT_TRUE(has(refusal(h, "(proc-run \"no-such-tool\" (list))"), "PermissionError"));
  EXPECT_EQ(lines.size(), before) << "nothing after the handle went";
}

} // namespace

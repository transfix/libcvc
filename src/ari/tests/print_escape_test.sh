#!/usr/bin/env bash
# print_escape_test.sh ARI DOC BACKEND
#
# A document's print never drives the user's terminal (the ariadne-stdio design, F1 and S3): DOC
# (print_escape.ari) prints an OSC 2 title from init:, before the screen, and from on_tick:, while
# `ari run --backend BACKEND` owns the screen, in a tmux pane of its own. on_tick: also sends one to
# stdout with msg-send and one to stderr with eprint.
#   1. The pane's title is none of them: init:'s line reached the terminal escaped, and on_tick:'s
#      went to the log (IO-Q10, S4).
#   2. The log (--log) has on_tick:'s three lines, escaped and labelled.
#   3. stderr, a file here, has them too, and at exit the summary counts them.
# Exits 77 (skipped) without tmux or without the backend in this ari.
set -euo pipefail
ari=$1 doc=$2 backend=$3

command -v tmux >/dev/null || { echo "no tmux: skipped"; exit 77; }
info=$("$ari" info 2>&1 || true)
case $backend in
  ftxui) want="terminal backend (FTXUI) *yes" ;;
  tvision) want="desktop backend (tvision) *yes" ;;
  *) echo "backend is ftxui or tvision, not $backend"; exit 2 ;;
esac
grep -q "$want" <<<"$info" || { echo "ari has no $backend backend: skipped"; exit 77; }

export LC_ALL=C.UTF-8 LANG=C.UTF-8
work=$(mktemp -d)
sock="ari-test-$$" # a tmux server of its own, never the user's
trap 'tmux -L "$sock" kill-server 2>/dev/null || true; rm -rf "$work"' EXIT
log="$work/run.log" err="$work/stderr"
# remain-on-exit keeps the pane, and what ari wrote at exit, after it quits.
tmux -L "$sock" -f /dev/null new-session -d -s ari -x 100 -y 30 \
  "TERM=xterm-256color '$ari' run --backend $backend --log '$log' '$doc' 2>'$err'; echo ari-exited; sleep 30"
tmux -L "$sock" set-option -t ari allow-rename on 2>/dev/null || true
tmux -L "$sock" set-option -t ari allow-set-title on 2>/dev/null || true

screen() { tmux -L "$sock" capture-pane -p -t ari; }
title() { tmux -L "$sock" display-message -p -t ari '#{pane_title}'; }
fail() {
  echo "FAIL: $1"
  echo "--- the pane's title: $(title)"
  echo "--- the $backend screen:"
  screen
  echo "--- the log:"
  cat "$log" 2>/dev/null || true
  echo "--- stderr:"
  cat "$err" 2>/dev/null || true
  exit 1
}
wait_for() {
  for _ in $(seq 1 100); do
    grep -qF -- "$1" <<<"$(screen)" && return 0
    sleep 0.1
  done
  return 1
}

wait_for "yes" || fail "the document never showed its tick"
sleep 0.5
case $(title) in
  *init-title*) fail "init:'s print retitled the terminal" ;;
  *tick-title*) fail "on_tick:'s print retitled the terminal" ;;
  *sent-title*) fail "on_tick:'s msg-send to stdout retitled the terminal" ;;
  *err-title*) fail "on_tick:'s eprint retitled the terminal" ;;
esac
grep -qF 'ari: print: "\x1b]2;tick-title\x07"' "$log" || fail "the log has no escaped line"
grep -qF 'ari: print: \x1b]2;sent-title\x07' "$log" || fail "the log has no line for msg-send's"
grep -qF 'ari: stderr: "\x1b]2;err-title\x07"' "$log" || fail "the log has no line for eprint's"
if grep -q $'\x1b' "$log"; then fail "the log has an ESC"; fi

tmux -L "$sock" send-keys -t ari C-c
wait_for "ari-exited" || fail "ari did not quit on Ctrl-C"
grep -qF "2 lines printed while the document ran" "$err" || fail "the summary did not count them"
grep -qF "1 line written to stderr while the document ran" "$err" ||
  fail "the summary did not count eprint's"
grep -qF 'ari: print: "\x1b]2;tick-title\x07"' "$err" || fail "stderr has no line for print's"
grep -qF 'ari: stderr: "\x1b]2;err-title\x07"' "$err" || fail "stderr has no line for eprint's"
if grep -q $'\x1b' "$err"; then fail "stderr has an ESC"; fi
echo "ok: $backend"

#!/usr/bin/env bash
# desktop_focus_test.sh ARI DOC BACKEND
#
# The keyboard focus on a real terminal (docs/roadmap/ARIADNE_SHELL_SH20.md F3): DOC
# (desktop_focus.ari) runs with `ari run --backend BACKEND` (ftxui or tvision) in a 100x30 tmux
# pane, and the test types SGR mouse reports at a cell, as a terminal does for a click there.
#   1. A click on the window "Where": ariadne.focus_on is "window".
#   2. A press on the bare desktop, over no window: "main". On tvision this settles that the
#      desktop's press reaches the document though tvision keeps a window current.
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
sock="ari-test-$$" # a tmux server of its own, never the user's
trap 'tmux -L "$sock" kill-server 2>/dev/null || true' EXIT
tmux -L "$sock" -f /dev/null new-session -d -s ari -x 100 -y 30 \
  "TERM=xterm-256color exec '$ari' run --backend $backend '$doc'"

screen() { tmux -L "$sock" capture-pane -p -t ari; }
fail() {
  echo "FAIL: $1"
  echo "--- the $backend screen:"
  screen
  exit 1
}
# Wait (up to 10 s) until the screen shows TEXT.
wait_for() {
  for _ in $(seq 1 100); do
    grep -qF -- "$1" <<<"$(screen)" && return 0
    sleep 0.1
  done
  return 1
}
# The 1-based column and row of the first cell showing TEXT, in characters.
cell_of() {
  local n=0 line prefix
  while IFS= read -r line; do
    n=$((n + 1))
    if [[ $line == *"$1"* ]]; then
      prefix=${line%%"$1"*}
      echo "$((${#prefix} + 1)) $n"
      return 0
    fi
  done < <(screen)
}
# A left click (press and release) at column COL, row ROW: the reports' bytes, typed into the pane.
click_at() {
  # shellcheck disable=SC2046 # one argument per byte
  tmux -L "$sock" send-keys -t ari -H $(printf '\033[<0;%d;%dM' "$1" "$2" | od -An -tx1)
  # shellcheck disable=SC2046
  tmux -L "$sock" send-keys -t ari -H $(printf '\033[<0;%d;%dm' "$1" "$2" | od -An -tx1)
  sleep 0.3
}

wait_for "focus" || fail "the window never opened"
at=$(cell_of "focus")
[ -n "$at" ] || fail "nothing shows 'focus'"
read -r col row <<<"$at"
click_at "$col" "$row"
wait_for "focus: window" || fail "a click on the window did not give it the focus"
click_at 80 25 # the bare desktop: no window there
wait_for "focus: main" || fail "a press on the bare desktop did not give the main view the focus"
echo "ari run --backend $backend: a press on the bare desktop leaves no window focused"

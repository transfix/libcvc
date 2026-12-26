#!/usr/bin/env bash
# desktop_focus_test.sh ARI DOC BACKEND
#
# The keyboard focus on a real terminal (docs/roadmap/ARIADNE_SHELL_SH20.md F3, F4): DOC
# (desktop_focus.ari) runs with `ari run --backend BACKEND` (ftxui or tvision) in a 100x30 tmux
# pane, and the test types SGR mouse reports at a cell, as a terminal does for a click there.
#   1. A press on the bare desktop, over no window: ariadne.focus_on is "main". It waits for the
#      focus the document starts with first: on tvision "window", the one tvision selects as it
#      inserts it, which the Runtime takes at tvision's next report (a press before that report
#      would race it); on FTXUI "main". On tvision this settles that the desktop's press reaches
#      the document though tvision keeps a window current.
#   2. A click on the window "Where": "window"; the bare desktop again: "main".
#   3. Where clicked, then the menu Pick and its item Mark it, whose box is over the bare desktop:
#      the item runs, and the focus stays on the window (a menu moves no focus).
#   4. The bare desktop, then Other's Shut button, which closes Other: the focus goes back to the
#      main view, which had it before (F4a), not to the window tvision selects in Other's place.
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

# Click the first cell showing TEXT.
click_on() {
  local at col row
  at=$(cell_of "$1")
  [ -n "$at" ] || fail "nothing shows '$1'"
  read -r col row <<<"$at"
  click_at "$col" "$row"
}
desktop() { click_at 10 26; } # the bare desktop: no window there, under every menu's box
# The focus line holds STATE for a second: it got there, and nothing moved it after.
holds() {
  wait_for "focus: $1" || return 1
  sleep 1
  grep -qF -- "focus: $1" <<<"$(screen)"
}

wait_for "focus: " && wait_for "Shut" && wait_for "Pick" || fail "the windows never opened"
start=main # the focus the document starts with (step 1)
if [ "$backend" = tvision ]; then start=window; fi
wait_for "focus: $start" || fail "the focus never settled where it starts: $start"
desktop
wait_for "focus: main" || fail "a press on the bare desktop did not give the main view the focus"
click_on "focus: "
wait_for "focus: window" || fail "a click on the window did not give it the focus"
desktop
wait_for "focus: main" || fail "a press on the bare desktop did not take the focus off the window"

click_on "focus: "
wait_for "focus: window" || fail "a click on the window did not give it the focus again"
click_on "Pick"
wait_for "Mark it" || fail "the menu Pick did not open"
click_on "Mark it"
wait_for "marked: yes" || fail "the menu item did not run"
holds window || fail "a click on a menu's item over the bare desktop moved the focus"

desktop
wait_for "focus: main" || fail "a press on the bare desktop did not give the main view the focus"
click_on "Shut"
for _ in $(seq 1 100); do
  grep -qF "Shut" <<<"$(screen)" || break
  sleep 0.1
done
grep -qF "Shut" <<<"$(screen)" && fail "Other did not close"
holds main || fail "the focused window closed: the focus did not go back to the main view"
echo "ari run --backend $backend: the desktop, a window, a menu and a closing window: F3, F4"

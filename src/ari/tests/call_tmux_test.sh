#!/usr/bin/env bash
# call_tmux_test.sh ARI DOC BACKEND COMPONENTS
#
# A call's window in a terminal (components/call.ari, ARIADNE_CALLS.md §5): DOC (call_terminal.ari)
# runs with `ari run --backend BACKEND` (ftxui or tvision) in a 100x40 tmux pane, the component
# library at COMPONENTS, driven by its keys.
#   1. It shows the call: titled by its call.title, live and encrypted, you, Bob, Cy (a guest,
#      talking) and a member that does not verify, by its reason and never by a name; and that
#      this device can't play it.
#   2. Tab to Safety code, Enter: the code shows, with its devices.
#   3. Tab on to Hang up, Enter: the call ends, "left".
# Exits 77 (skipped) without tmux or without the backend in this ari.
set -euo pipefail
ari=$1 doc=$2 backend=$3 components=$4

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
tmux -L "$sock" -f /dev/null new-session -d -s ari -x 100 -y 40 \
  "TERM=xterm-256color exec '$ari' run --backend $backend --component-path '$components' '$doc'"

screen() { tmux -L "$sock" capture-pane -p -t ari; }
# Wait (up to 10 s) until the screen shows TEXT.
wait_for() {
  for _ in $(seq 1 100); do
    grep -qF -- "$1" <<<"$(screen)" && { sleep 0.3; return 0; }
    sleep 0.1
  done
  return 1
}
fail() {
  echo "FAIL: $1"
  echo "--- the $backend screen:"
  screen
  exit 1
}
keys() { tmux -L "$sock" send-keys -t ari "$@"; }

# 1. The call.
wait_for "live, end-to-end encrypted" || fail "the call never went live"
for want in "Call with Bob and Cy" "You" "Bob" "Cy" "guest" "talking" \
  "not verified: its call token" "can't play the call"; do
  grep -qF -- "$want" <<<"$(screen)" || fail "the window does not show '$want'"
done
grep -qF "Mallory" <<<"$(screen)" && fail "a name that was not verified shows"
grep -qF "12345 67890" <<<"$(screen)" && fail "the safety code shows before it is asked for"
echo "ari run --backend $backend: the call's title, members, who talks and the no-audio line show"

# 2. Tab to Safety code, Enter.
keys Tab
sleep 0.3
keys Enter
wait_for "12345 67890 13579 24680   (3 devices)" || fail "Enter on Safety code did not show the code"
echo "ari run --backend $backend: the safety code shows on demand"

# 3. On to Hang up (the next button: Tab, Enter; once more if the focus came back to the code's).
for _ in 1 2 3; do
  keys Tab
  sleep 0.3
  keys Enter
  wait_for "ended: left" && break
done
grep -qF "ended: left" <<<"$(screen)" || fail "Hang up did not end the call"
echo "ari run --backend $backend: Hang up ended the call"

#!/usr/bin/env bash
# tooltip_wrap_test.sh ARI DOC BACKEND
#
# A long tooltip (ARIADNE_SPEC.md §10.2) on a real terminal: DOC (tooltip_wrap.ari) runs with
# `ari run --backend BACKEND` (ftxui or tvision) in a 100x30 tmux pane, driven by its keys.
#   1. Tab focuses a checkbox near the bottom-right corner whose tooltip is several rows wide: it
#      shows wrapped to the pane's columns, its first words and its last both on the screen (one
#      row cut at the right edge before the wrap), its last row the pane's last on ftxui, the row
#      above the status line on tvision, whose keys still show.
#   2. Tab again: the next checkbox's short tooltip is one row, where a tooltip always was: the
#      pane's last row on ftxui, the status line on tvision.
#   3. Tab a third time: a tooltip with options (`tooltip:` as a map) in its frame, no wider than
#      its max_width: (40 cells), its frame's foot the pane's last row on ftxui, the row above the
#      status line on tvision.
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
# Wait (up to 10 s) until the screen shows TEXT (or, with "!" first, until it does not).
wait_for() {
  local not=0 text=$1
  if [ "$text" = "!" ]; then
    not=1
    text=$2
  fi
  for _ in $(seq 1 100); do
    if grep -qF -- "$text" <<<"$(screen)"; then
      [ $not = 0 ] && { sleep 0.3; return 0; }
    else
      [ $not = 1 ] && { sleep 0.3; return 0; }
    fi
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
row() { screen | sed -n "$1p"; } # the pane's row N, from 1

wait_for "Long" || fail "the document never showed its window"

# 1. Tab: the long tooltip, wrapped.
keys Tab
wait_for "Starts here." || fail "Tab did not show the long tooltip"
wait_for "Ends here." || fail "the long tooltip's last words are not on the screen (not wrapped)"
if [ "$backend" = tvision ]; then
  row 30 | grep -qF "Alt-X" || fail "the status line's keys are gone"
  row 29 | grep -qF "Ends here." || fail "the tooltip's last row is not just above the status line"
else
  row 30 | grep -qF "Ends here." || fail "the tooltip's last row is not the pane's last"
fi
n=$(screen | grep -cF "lazy dog" || true)
[ "$n" -ge 3 ] || fail "the long tooltip is not on several rows ($n)"
echo "ari run --backend $backend: the long tooltip wrapped to the pane, all of it shown"

# 2. Tab again: the short one, one row where a tooltip always was.
keys Tab
wait_for "A short tip" || fail "Tab did not show the short tooltip"
wait_for ! "Ends here." || fail "the long tooltip stayed"
row 30 | grep -qF "A short tip" || fail "the short tooltip is not on the last row"
echo "ari run --backend $backend: the short tooltip is one row on the last"

# 3. Tab a third time: the tooltip with options, framed and kept to 40 cells.
keys Tab
wait_for "Framed starts." || fail "Tab did not show the tooltip with options"
wait_for "Framed ends." || fail "the tooltip with options is not all shown"
foot=30
if [ "$backend" = tvision ]; then
  row 30 | grep -qF "Alt-X" || fail "the status line's keys are gone"
  foot=29
fi
row $foot | grep -q "^└─*┘" || fail "row $foot is not the frame's foot"
width=$(row $foot | sed 's/^\(└─*┘\).*/\1/' | wc -m)
[ "$width" -le 41 ] || fail "the frame is wider than max_width: 320 (40 cells): $((width - 1))"
screen | grep -F "Framed ends." | grep -q "^│  " || fail "the text is not inside the frame's padding"
echo "ari run --backend $backend: the tooltip with options is framed, 40 cells at most"

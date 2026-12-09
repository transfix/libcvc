#!/usr/bin/env bash
# shell_tmux_test.sh ARI SHELL CATALOG COMPONENTS BACKEND
#
# The Ariadne shell (cvc://components/shell.ari, docs/roadmap/ARIADNE_SHELL.md SH1) on a real
# terminal: `ari run --backend BACKEND` in a 160x40 tmux pane, on CATALOG (shell_apps.json) with
# `--open counter,json_feed`, the component library at COMPONENTS.
#   1. The bar is the shell's own, Apps, Settings, Help and Windows: the two applications it opened at
#      start are submenus of Apps, not titles of the bar (app_menus: Apps, ARIADNE_SHELL.md 4.9,
#      SH19; ARIADNE.md §6.8, §5.25).
#   2. The JSON feed's window draws its title (the windows overlap, so the Counter's may be under
#      it).
#   3. On FTXUI, the Apps menu (F10) lists the catalog by name alone, with no icon or letter tile
#      (SH10: a terminal draws no pictures in a menu).
#   4. Apps › Counter › Add one runs in Counter's scope: its tray badge comes to 1 (SH19: the
#      submenu cascades, and Counter's role: app menu is spliced into it).
# The AppRuntime stand-in (ariadne_runtime_test's AriadneComponents.ShellOpensItsCatalogOnDemand)
# covers the same document with Close and Open again. Exits 77 (skipped) without tmux or without
# the backend in this ari.
set -euo pipefail
ari=$1 shell=$2 catalog=$3 components=$4 backend=$5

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
tmux -L "$sock" -f /dev/null new-session -d -s ari -x 160 -y 40 \
  "TERM=xterm-256color exec '$ari' run --backend $backend --component-path '$components' '$shell' --catalog '$catalog' --open counter,json_feed"

screen() { tmux -L "$sock" capture-pane -p -t ari; }
# Wait (up to 15 s) until the screen shows TEXT.
wait_for() {
  for _ in $(seq 1 150); do
    if grep -qF -- "$1" <<<"$(screen)"; then
      sleep 0.3
      return 0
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

wait_for "Apps" || fail "the shell's Apps menu never showed"
wait_for "★" || fail "the Counter application never started (its tray icon)"
bar=$(screen | head -n 1)
# The titles, before the tray at the right end: the shell's three, and no application's.
titles=$(sed -E 's/ {3,}.*//; s/^ +//' <<<"$bar")
[ "$titles" = "Apps  Settings  Help  Windows" ] || fail "the bar's titles are not Apps  Settings  Help  Windows: '$titles'"
echo "ari run --backend $backend: the shell's bar reads $titles"

# The feed's window (the windows overlap: the Counter's may be under it, so its text is not
# looked for).
wait_for "tx.wtf/public" || fail "the JSON feed's window never drew its title"
echo "ari run --backend $backend: the JSON feed's window drew"

# 3. On FTXUI the Apps menu, opened with F10, lists the catalog by name alone: a terminal draws no
# pictures in a menu, so no icon and no letter tile goes before a name (ARIADNE_SHELL.md 4.9).
if [ "$backend" = ftxui ]; then
  tmux -L "$sock" send-keys -t ari F10
  wait_for "Launcher..." || fail "F10 did not open the Apps menu"
  wait_for "Tray demo" || fail "the Apps menu does not list the tray demo"
  menu=$(screen)
  for tile in "T Tray demo" "J JSON feed" "C Counter"; do
    grep -qF "$tile" <<<"$menu" && fail "an icon's letter went before a name: $tile"
  done
  tmux -L "$sock" send-keys -t ari Escape
  echo "ari run --backend $backend: the Apps menu lists the catalog by name alone"
fi

# 4. Apps › Counter › Add one. Counter is the last row of Apps, so Up from its first reaches it; a
# submenu opens with Return. FTXUI focuses the submenu's first item; tvision opens it with
# nothing selected, and its bar's F10 only selects Apps, so Down opens the menu first.
keys() {
  for k in "$@"; do
    tmux -L "$sock" send-keys -t ari "$k"
    sleep 0.4
  done
}
if [ "$backend" = ftxui ]; then
  keys F10 Up Enter
else
  keys F10 Down Up Enter Down
fi
wait_for "Add one" || fail "Apps › Counter did not open its submenu"
keys Enter
for _ in $(seq 1 50); do
  grep -qF "★1" <<<"$(screen | head -n 1)" && break
  sleep 0.1
done
grep -qF "★1" <<<"$(screen | head -n 1)" || fail "Apps › Counter › Add one did not count"
echo "ari run --backend $backend: Apps › Counter › Add one ran in Counter's scope"

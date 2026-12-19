#!/usr/bin/env bash
# shell_sandbox_tmux_test.sh ARI SHELL COMPONENTS BACKEND
#
# The Ariadne shell (cvc://components/shell.ari) on a real terminal, with a sandboxed application
# in a process of its own (docs/roadmap/ARIADNE_SHELL_SH17.md 4.12, SH17c): `ari run --backend
# BACKEND` in a 160x40 tmux pane, its "Run each in a process of its own" setting at Always (1,
# whatever the platform confines), and a document from a file (not a catalog's, so it runs as
# file:<dir>) opened as an entry.
#   1. The application works: its window draws, with what its on_tick:, run in its process, wrote;
#      and (SH17d-4b) `ari` shows a picture: its image:, decoded in its process, is on the screen in
#      half-block cells.
#   2. What its process prints leaves the screen intact: its stdout and stderr are the shell's log.
#   3. A Ctrl-C closes the shell, and the shell closes the application's process.
# Exits 77 (skipped) without tmux, without the backend in this ari, or without an ari-sandbox
# beside it (a libcvc built without sandbox processes runs such a document in its own process).
set -euo pipefail
ari=$1 shell=$2 components=$3 backend=$4

command -v tmux >/dev/null || { echo "no tmux: skipped"; exit 77; }
info=$("$ari" info 2>&1 || true)
case $backend in
  ftxui) want="terminal backend (FTXUI) *yes" ;;
  tvision) want="desktop backend (tvision) *yes" ;;
  *) echo "backend is ftxui or tvision, not $backend"; exit 2 ;;
esac
grep -q "$want" <<<"$info" || { echo "ari has no $backend backend: skipped"; exit 77; }
bin=$(dirname "$ari")
if [ ! -x "$bin/ari-sandbox" ] && [ ! -x "$bin/../bin/ari-sandbox" ]; then
  echo "no ari-sandbox beside ari (no sandbox processes in this build): skipped"
  exit 77
fi

export LC_ALL=C.UTF-8 LANG=C.UTF-8
dir=$(mktemp -d)
sock="ari-test-$$" # a tmux server of its own, never the user's
as="tmuxbox$$"     # an entry id of its own: no other run's process has it
trap 'tmux -L "$sock" kill-server 2>/dev/null || true; rm -rf "$dir"' EXIT
cat >"$dir/boxed.ari" <<'EOF'
meta: { name: Boxed, min_libcvc: "0.0.0" }
on_tick: |
  (state-set "mark" "written-in-its-process")
  (state-set "said" (str-concat "picture-" (state-get "pic")))
  (print "printed-by-its-process")
root:
  - window: Boxed out of process
    children:
      - text: "mark"
        bind: mark
      - text: "said"
        bind: said
      - image: pic
        src: cvc://checker.png
        size: [160, 96]
        status: pic
EOF
printf '{"demos": []}\n' >"$dir/apps.json" # the shell's --catalog is required; none listed
mkdir -p "$dir/cache"
# ari's flags (--set among them) go before the document; what follows it is the shell's own
# arguments. Its caches, its saved settings and its warnings (--log) in the test's own directory;
# its stderr stays the terminal's, so step 2 sees anything that reaches the screen.
# A sandboxed document reads no file:// URI (4.12): its picture is a cvc:// one, on the search path.
media=$(cd "$(dirname "$0")/media" && pwd)
tmux -L "$sock" -f /dev/null new-session -d -s ari -x 160 -y 40 \
  "TERM=xterm-256color XDG_CACHE_HOME='$dir/cache' CVC_ARIADNE_PATH='$media' '$ari' run \
     --no-saved-settings --backend $backend --graphics color --component-path '$components' \
     --log '$dir/ari.log' \
     --set shell.settings.processes.own=1 --set 'shell.apps.$as.uri=$dir/boxed.ari' \
     '$shell' --catalog '$dir/apps.json'; \
   echo ari-exited; sleep 30"

screen() { tmux -L "$sock" capture-pane -p -t ari 2>&1; }
# Wait (up to 30 s) until the screen shows TEXT.
wait_for() {
  for _ in $(seq 1 300); do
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
  echo "--- ari's warnings (--log):"
  cat "$dir/ari.log" 2>/dev/null || true
  exit 1
}

# 1. It works, in its process.
wait_for "Boxed out of process" || fail "the sandboxed application's window never drew"
wait_for "written-in-its-process" || fail "what its on_tick: wrote never showed"
pid=""
if command -v pgrep >/dev/null; then
  pid=$(pgrep -f "ari-sandbox.* --app $as" | head -n 1 || true)
  [ -n "$pid" ] || fail "no ari-sandbox process runs the application"
fi
echo "ari run --backend $backend: the sandboxed application works in its own process ${pid:+($pid)}"
wait_for "picture-ready" || fail "its picture never came ready"
blocks=$(screen | grep -o '[▀▄]' | wc -l)
[ "$blocks" -ge 20 ] || fail "only $blocks half-block cells: its picture is not on the screen"
echo "ari run --backend $backend: its picture, decoded in its process, shows ($blocks cells)"

# 2. What its process printed is not on the screen.
sleep 1
screen | grep -qF "printed-by-its-process" && fail "what its process printed reached the screen"
echo "ari run --backend $backend: what its process printed left the screen intact"

# 3. A Ctrl-C closes the shell, and the shell closes its process.
tmux -L "$sock" send-keys -t ari C-c
wait_for "ari-exited" || fail "a Ctrl-C did not close the shell"
if [ -n "$pid" ]; then
  for _ in $(seq 1 50); do
    kill -0 "$pid" 2>/dev/null || break
    sleep 0.1
  done
  kill -0 "$pid" 2>/dev/null && fail "its process ($pid) outlived the shell"
fi
echo "ari run --backend $backend: a Ctrl-C closed the shell and its application's process"

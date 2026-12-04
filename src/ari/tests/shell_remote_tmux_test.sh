#!/usr/bin/env bash
# shell_remote_tmux_test.sh ARI SHELL COMPONENTS BACKEND
#
# The nicotina golden on a real terminal (docs/roadmap/ARIADNE_SHELL.md 4.12, SH15): the Ariadne
# shell (cvc://components/shell.ari) under `ari run --net --backend BACKEND` in a 160x48 tmux pane,
# its catalog one fixture feed (a stand-in for nicotina: a post whose link's on_link: asks the
# shell to open it with app-open), opened at start. A local server serves an archive `ari pack`
# made and signed: a document with a scene, an import and a dataset.
#   1. A link to a page is not a document: the feed says so and copies it, and nothing opens.
#   2. A click on the post's link (the mouse report a terminal sends, typed into the pane) opens the
#      archive at once, beside the feed: its window draws, its title carrying its badge (where it
#      comes from, pinned, signed), and its imported panel shows its dataset loaded. ari draws no
#      scene, and the document lists its scene as optional, so it opens without it.
# shell_remote_golden (GTest, GL-free and on FTXUI) checks the whole of 4.12's list from the same
# fixtures over https; cvcgl_shell_remote_golden its scene window's picture. The server here is
# http on localhost, which the shell accepts from localhost alone, for tests. Exits 77 (skipped)
# without tmux, python3 or the backend in this ari, or with an ari that cannot sign archives.
set -euo pipefail
ari=$1 shell=$2 components=$3 backend=$4

command -v tmux >/dev/null || { echo "no tmux: skipped"; exit 77; }
command -v python3 >/dev/null || { echo "no python3: skipped"; exit 77; }
info=$("$ari" info 2>&1 || true)
case $backend in
  ftxui) want="terminal backend (FTXUI) *yes" ;;
  tvision) want="desktop backend (tvision) *yes" ;;
  *) echo "backend is ftxui or tvision, not $backend"; exit 2 ;;
esac
grep -q "$want" <<<"$info" || { echo "ari has no $backend backend: skipped"; exit 77; }

export LC_ALL=C.UTF-8 LANG=C.UTF-8
work=$(mktemp -d "${TMPDIR:-/tmp}/ari-shell-remote.XXXXXX")
sock="ari-remote-$$" # a tmux server of its own, never the user's
server=
cleanup() {
  tmux -L "$sock" kill-server 2>/dev/null || true
  [ -n "$server" ] && kill "$server" 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

# The application a post links to, packed and signed with a key made here.
app=$work/orrery
mkdir -p "$app/lib" "$app/data" "$work/site"
cat >"$app/main.ari" <<'EOF'
meta: { name: Orrery, description: Planets around a sun, version: 1.0.0, min_libcvc: "0.0.0" }
requires:
  - {name: gl.scene, optional: true}
import: lib/panel.ari
data:
  sun: data/sun.off
init: (state-set "inits" "1")
scene:
  nodes:
    - { node: sun, source: { data: sun }, material: { color: [1.0, 0.72, 0.18] } }
    - { node: earth, type: geometry, source: { sphere: 0.35 }, transform: { position: [1.7, 0.4, -0.3] } }
windows:
  - include: panel
EOF
cat >"$app/lib/panel.ari" <<'EOF'
units:
  panel:
    window: Orrery
    size: [680, 120]
    children:
      - text: Mercury Venus Earth Mars
      - text: "Sun"
        bind: data.sun.status
EOF
printf 'OFF\n6 8 0\n1 0 0\n-1 0 0\n0 1 0\n0 -1 0\n0 0 1\n0 0 -1\n3 0 2 4\n3 2 1 4\n3 1 3 4\n3 3 0 4\n3 2 0 5\n3 1 2 5\n3 3 1 5\n3 0 3 5\n' \
  >"$app/data/sun.off"
if ! "$ari" pack --new-key "$work/alice.key" >/dev/null 2>"$work/pack.err"; then
  echo "this ari cannot make signing keys: skipped"
  cat "$work/pack.err"
  exit 77
fi
packed=$("$ari" pack "$app" -o "$work/site/orrery.aria" --sign "$work/alice.key" --publisher alice)
pin=$(sed -n 's/^sha256 //p' <<<"$packed")
[ -n "$pin" ] || { echo "FAIL: ari pack printed no sha256: $packed"; exit 1; }
printf '<html><body>a page</body></html>\n' >"$work/site/about.html"

# The site, on a port of its own.
python3 -I -c '
import functools, http.server, socketserver, sys
handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
class Server(socketserver.TCPServer):
    allow_reuse_address = True
with Server(("127.0.0.1", 0), handler) as s:
    with open(sys.argv[2], "w") as f:
        f.write(str(s.server_address[1]))
    s.serve_forever()
' "$work/site" "$work/port" 2>"$work/server.log" &
server=$!
for _ in $(seq 1 50); do [ -s "$work/port" ] && break; sleep 0.1; done
port=$(cat "$work/port")
origin="http://localhost:$port"

# The feed: nicotina's open-link, for a link it does not follow itself.
cat >"$work/feed.ari" <<EOF
meta: { name: Feed, description: Posts with links, min_libcvc: "0.0.0" }
requires:
  - {name: request.open, optional: true}
  - {name: text.runs, optional: true}
functions: |
  (defun open-link (href)
    (if (has? "request.open")
      (begin
        (set r (app-open href (dict "from" "posted by @bob")))
        (state-set "kind" (get-attr r "kind"))
        (if (= (get-attr r "kind") "other") (state-set "copied" href)))
      (state-set "copied" href)))
windows:
  - window: Feed
    size: [560, 200]
    children:
      - text: ""
        runs: ["@bob: ", {text: "orrery-link", href: "$origin/orrery.aria#sha256=$pin"}]
        on_link: (open-link (get-attr event "href"))
      - text: ""
        runs: ["@bob: ", {text: "about-link", href: "$origin/about.html"}]
        on_link: (open-link (get-attr event "href"))
      - text: Last answer
        bind: kind
      - text: Copied
        bind: copied
EOF
printf '{"demos": [{"slug": "feed", "title": "Feed", "desc": "posts", "doc": "feed.ari"}]}\n' \
  >"$work/apps.json"

# Its caches and its saved settings in the test's own directory, never the user's.
tmux -L "$sock" -f /dev/null new-session -d -s ari -x 160 -y 48 \
  "TERM=xterm-256color XDG_CACHE_HOME='$work/cache' CVC_DATA_CACHE='$work/data' exec '$ari' run --net --no-saved-settings --backend $backend --component-path '$components' '$shell' --catalog '$work/apps.json' --open feed 2>'$work/ari.err'"

screen() { tmux -L "$sock" capture-pane -p -t ari; }
wait_for() { # wait_for TEXT [SECONDS]: until the screen shows TEXT
  for _ in $(seq 1 $((${2:-15} * 10))); do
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
  echo "--- ari's stderr:"
  cat "$work/ari.err" 2>/dev/null || true
  exit 1
}
# The 1-based column and row of the first cell showing TEXT, counted in characters.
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
# A left click on the cell showing TEXT: the press and the release a terminal reports (SGR).
click() {
  local at col row
  at=$(cell_of "$1")
  [ -n "$at" ] || fail "nothing on the screen shows '$1'"
  read -r col row <<<"$at"
  col=$((col + 2)) # inside the link's text, not on its first cell
  # shellcheck disable=SC2046 # one argument per byte
  tmux -L "$sock" send-keys -t ari -H $(printf '\033[<0;%d;%dM' "$col" "$row" | od -An -tx1)
  # shellcheck disable=SC2046
  tmux -L "$sock" send-keys -t ari -H $(printf '\033[<0;%d;%dm' "$col" "$row" | od -An -tx1)
  sleep 0.3
}

wait_for "orrery-link" || fail "the feed never drew its posts"
echo "ari run --backend $backend: the shell opened the feed from its catalog"

# 1. A page is not a document: the feed copies it, and nothing opens.
click "about-link"
wait_for "Last answer: other" || fail "the page did not come back as kind other"
wait_for "Copied: $origin/about.html" || fail "the feed did not copy the page's link"
echo "ari run --backend $backend: a page comes back as kind other, and the feed copies it"

# 2. The archive opens at once, beside the feed, with its badge.
click "orrery-link"
wait_for "Mercury Venus Earth Mars" 20 || fail "a click on the link did not open the archive"
grep -qF "Open Orrery?" <<<"$(screen)" && fail "it asks for nothing beyond the sandbox, but a sheet came up"
wait_for "Orrery [localhost:$port" || fail "its window's title carries no badge naming its origin"
wait_for "Sun: ready" 20 || fail "its dataset never loaded from its archive"
echo "ari run --backend $backend: a click opened the signed archive at once, its badge in its title"
# The badge's words, as far as the window's title shows them (a narrow window cuts a long one):
# where it comes from, pinned by its link, signed (its publisher unverified: ari asks no account).
row=$(screen | grep -F "Orrery [localhost:$port" | head -n 1)
grep -qF "Orrery [localhost:$port, pinned, signed" <<<"$row" ||
  fail "its badge does not say pinned and signed: $row"
echo "ari run --backend $backend: its badge says where it comes from, pinned and signed"

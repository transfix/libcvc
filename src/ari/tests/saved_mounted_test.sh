#!/usr/bin/env bash
# saved_mounted_test.sh ARI
#
# transfix/libcvc#2030: a mounted application's own saved: keys last across runs. The issue's two
# documents: child.ari counts its runs in a saved key, outer.ari mounts it and keeps a key of its
# own, and each quits after a few ticks. `ari run --settings-dir DIR` in a tmux pane (ari run needs
# a terminal), twice each, DIR a fresh directory for each case:
# - child.ari alone keeps its count in its own file's leaves, as before: 2 after the second run;
# - mounted under outer.ari, its count is kept in the record outer's file keeps for it, so the
#   second run counts 2 there, and outer's own leaves never hold it.
# Exit 77 (skipped) without tmux or python3.
set -euo pipefail
ari=$1
export LC_ALL=C.UTF-8 LANG=C.UTF-8 TERM=xterm-256color
command -v tmux >/dev/null || { echo "no tmux: not checked"; exit 77; }
command -v python3 >/dev/null || { echo "no python3: not checked"; exit 77; }

work=$(mktemp -d)
sock="ari-saved-mounted-$$" # a tmux server of its own, never the user's
trap 'tmux -L "$sock" kill-server 2>/dev/null || true; rm -rf "$work"' EXIT

cat >"$work/child.ari" <<'EOF'
meta: { name: savedchild, min_libcvc: 4.0.12 }
saved: [x.k]
init: |
  (state-set "x.k" (str (+ 1 (int (if (or (is-null (state-get "x.k")) (= (state-get "x.k") "")) "0" (state-get "x.k"))))))
  (print (str-concat "child run " (state-get "x.k")))
on_tick: |
  (state-set "x.t" (str (+ 1 (int (if (is-null (state-get "x.t")) "0" (state-get "x.t"))))))
  (if (> (int (state-get "x.t")) 20) (quit 0) nil)
root:
  - text: ""
    bind: x.k
EOF
cat >"$work/outer.ari" <<'EOF'
meta: { name: savedouter, min_libcvc: 4.0.12 }
saved: [o.s]
init: |
  (state-set "apps.c.uri" "child.ari")
  (state-set "o.t" "0")
on_tick: |
  (state-set "o.t" (str (+ 1 (int (state-get "o.t")))))
  (if (> (int (state-get "o.t")) 40) (quit 0) nil)
root:
  - mounts: apps
EOF

# One `ari run` of DOC (in $work) with its settings in DIR, until it quits.
run() {
  local dir=$1 doc=$2
  mkdir -p "$dir"
  tmux -L "$sock" -f /dev/null new-session -d -s ari -x 80 -y 20 \
    "cd '$work' && TERM=xterm-256color exec '$ari' run --settings-dir '$dir' '$doc' 2>>'$work/err'"
  for _ in $(seq 1 300); do
    tmux -L "$sock" has-session -t ari 2>/dev/null || return 0
    sleep 0.1
  done
  echo "ari run $doc did not quit within 30 s:"
  tmux -L "$sock" capture-pane -p -t ari || true
  cat "$work/err" || true
  exit 1
}

# What FILE keeps: KIND is "own" (its leaves) or "child" (the leaves of its record for child.ari);
# prints KEY's value, or "(none)".
kept() {
  python3 - "$1" "$2" "$3" <<'EOF'
import json, sys
path, kind, key = sys.argv[1:4]
s = json.load(open(path))
if kind == "own":
    leaves = s.get("leaves", {})
else:
    recs = [a for a in s.get("apps", []) if a.get("uri", "").endswith("/child.ari")]
    leaves = recs[0].get("leaves", {}) if len(recs) == 1 else {}
print(leaves.get(key, "(none)"))
EOF
}

check() { # WHAT WANT GOT
  if [ "$2" != "$3" ]; then
    echo "FAIL: $1: want '$2', got '$3'"
    for f in "$work"/A/*.settings "$work"/B/*.settings; do [ -f "$f" ] && { echo "== $f"; cat "$f"; }; done
    echo "== stderr"; cat "$work/err" 2>/dev/null || true
    exit 1
  fi
  echo "ok: $1: $3"
}

# The outermost case, unchanged: child.ari alone, twice.
run "$work/A" child.ari
check "child.ari alone, first run" 1 "$(kept "$work/A/savedchild.settings" own x.k)"
run "$work/A" child.ari
check "child.ari alone, second run" 2 "$(kept "$work/A/savedchild.settings" own x.k)"

# Mounted under outer.ari, twice: its count is in outer's record for it.
run "$work/B" outer.ari
check "child.ari mounted, first run" 1 "$(kept "$work/B/savedouter.settings" child x.k)"
run "$work/B" outer.ari
check "child.ari mounted, second run" 2 "$(kept "$work/B/savedouter.settings" child x.k)"
check "its unsaved key" "(none)" "$(kept "$work/B/savedouter.settings" child x.t)"
check "outer's own leaves" "(none)" "$(kept "$work/B/savedouter.settings" own x.k)"
[ ! -e "$work/B/savedchild.settings" ] || { echo "FAIL: a mounted child wrote a file of its own"; exit 1; }
echo "ok: the mounted child kept its count in outer's record"

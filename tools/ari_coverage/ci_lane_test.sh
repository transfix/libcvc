#!/usr/bin/env bash
# ci_lane.sh's plain-text report, ari-coverage.txt, against the report it reads (ACV-8, ACV-9):
# `ari test --coverage` runs src/cvc/tests/ari_coverage/runtime.ari, whose three tests each get an
# lcov record of their own (TN:), and `ci_lane.sh report` reports it. In ari-coverage.txt the
# file's lines and the totals must be the summary's: a line is one line however many of the
# file's records list it. (Adding the records' LF and LH up instead counted a line once per test
# that ran it: CVC-DBG/grl-snam-dbg's client.ari, 590 lines, read 1102/1278 against the summary's
# 243 of 278.)
#
# Usage: ci_lane_test.sh ARI. Exits 77 (skipped) when ari lacks FTXUI or yaml-cpp, as
# ari_coverage_test does.
set -uo pipefail

[ $# -eq 1 ] || { echo "usage: $0 ARI" >&2; exit 2; }
ari="$1"
here=$(cd "$(dirname "$0")" && pwd)
fixtures=$(cd "$here/../../src/cvc/tests/ari_coverage" && pwd)

info=$("$ari" info 2>&1)
if ! grep -q 'terminal backend (FTXUI) *yes' <<<"$info" ||
  ! grep -q '\.ari loader (yaml-cpp) *yes' <<<"$info"; then
  echo "skipped: ari lacks FTXUI or yaml-cpp"
  exit 77
fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# The lane's own variables: no shard of this run in a coverage lane's directory, and no fixture
# summary in a CI job's summary.
unset CVC_ARI_COVERAGE GITHUB_STEP_SUMMARY

failed=0
fail() {
  echo "FAIL: $*"
  failed=1
}

# One of the fixture's tests raises on purpose, so `ari test` exits 1; the shard is what counts.
"$ari" test --coverage "$tmp/shards" "$fixtures/runtime.ari" >"$tmp/test.log" 2>&1
if ! ls "$tmp/shards"/*.json >/dev/null 2>&1; then
  cat "$tmp/test.log"
  echo "FAIL: ari test --coverage wrote no shard"
  exit 1
fi

printf 'gate fixture runtime.ari\n' >"$tmp/code_base.txt"
if ! bash "$here/ci_lane.sh" report --ari "$ari" --code-base "$tmp/code_base.txt" \
  --shards "$tmp/shards" --root "$fixtures" --out "$tmp/out" >"$tmp/lane.log" 2>&1; then
  cat "$tmp/lane.log"
  echo "FAIL: ci_lane.sh report failed"
  exit 1
fi
out="$tmp/out"

# What the check needs: the file in more than one lcov record (what ran outside every test, and
# each test's own).
records=$(grep -c '^SF:runtime\.ari$' "$out/ari-coverage.info")
[ "$records" -gt 1 ] || fail "runtime.ari has $records lcov record(s), not one per test and one more"

# The summary's figures: "**Gated document %: P %** (H of L lines, 1 files)".
read -r hit lines < <(sed -n 's/^\*\*Gated document %: .*\*\* (\([0-9]*\) of \([0-9]*\) lines.*/\1 \2/p' \
  "$out/summary.md")
[ -n "${hit:-}" ] && [ -n "${lines:-}" ] || fail "no gated figure in summary.md"

# ari-coverage.txt: the headline and the file's row, as the summary has them.
grep -q "^Gated document %: .* ($hit of $lines lines, 1 files;" "$out/ari-coverage.txt" ||
  fail "ari-coverage.txt's gated figure is not the summary's $hit of $lines lines"
grep -q "^Every area: .* ($hit of $lines lines, 1 files)" "$out/ari-coverage.txt" ||
  fail "ari-coverage.txt's figure over every area is not the summary's $hit of $lines lines"
row=$(awk '$1 == "runtime.ari" { print $3 }' "$out/ari-coverage.txt")
[ "$row" = "$hit/$lines" ] || fail "runtime.ari reads '$row' lines in ari-coverage.txt, not $hit/$lines"
! grep -q 'disagree' "$tmp/lane.log" || fail "ci_lane.sh warned that the lcov disagrees with the summary"

if [ "$failed" -ne 0 ]; then
  echo "--- summary.md"
  cat "$out/summary.md"
  echo "--- ari-coverage.txt"
  cat "$out/ari-coverage.txt"
  echo "--- ci_lane.sh's output"
  cat "$tmp/lane.log"
  exit 1
fi
echo "ok: runtime.ari $hit/$lines in ari-coverage.txt and the summary ($records lcov records)"

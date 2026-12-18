#!/usr/bin/env bash
# The Ariadne document and DSL coverage lane: its report and its gate (transfix/workstreams
# ariadne-coverage, ACV-6; docs/ARIADNE.md section 13, "Document coverage").
#
#   ci_lane.sh report --ari BIN --code-base FILE --shards DIR --out DIR
#                     [--root DIR] [--genhtml BIN] [--map FROM=TO]... [--title TEXT]
#   ci_lane.sh gate   --summary FILE [--min PCT]
#
# report: adds up the ari-coverage/1 shards that a run with CVC_ARI_COVERAGE=DIR (or a host's
#   --coverage DIR) wrote into --shards, over the code base, with `ari coverage report --strict`:
#   the gated figure is the strict one, so it never over-reports (ACV-D3). Into --out it writes
#     ari-coverage.info   the lcov (strict), for genhtml and Codecov;
#     summary.md          the report's Markdown summary (strict), which `gate` reads;
#     summary-loose.md    the same without --strict, for the strict/loose gap (ACV-D3);
#     html/               genhtml's pages, when --genhtml names it.
#   It appends the summary to $GITHUB_STEP_SUMMARY when that is set. A shard directory with no
#   shard in it is an error: the run measured nothing.
# gate: reads the gated document % from summary.md and fails when it is below --min (default:
#   $ARI_COVERAGE_MIN). With no minimum it only reports, as ACV-D5's first two weeks do.
#
# Plain bash, `ari` and lcov's genhtml, and no path of libcvc's own, so that another repository's
# CI can run it with its own code_base.txt and a released `ari`: .github/workflows/ari-coverage.yml
# (ACV-9) does, for any repository that calls it.
set -euo pipefail

usage() {
  sed -n '5,7p' "$0" | sed 's/^# //' >&2
  exit 2
}

# The gated document % in a summary.md, as a number ("" when the report has none, "n/a").
gated_percent() {
  sed -n 's/^\*\*Gated document %: \([0-9][0-9.]*\) %\*\*.*/\1/p' "$1" | head -n 1
}

report() {
  local ari="" code_base="" shards="" out="" root="." genhtml="" title="Ariadne document coverage"
  local -a map=()
  while [ $# -gt 0 ]; do
    case "$1" in
      --ari) ari="$2"; shift 2 ;;
      --code-base) code_base="$2"; shift 2 ;;
      --shards) shards="$2"; shift 2 ;;
      --out) out="$2"; shift 2 ;;
      --root) root="$2"; shift 2 ;;
      --genhtml) genhtml="$2"; shift 2 ;;
      --map) map+=(--map "$2"); shift 2 ;;
      --title) title="$2"; shift 2 ;;
      *) echo "ci_lane.sh report: unknown argument '$1'" >&2; usage ;;
    esac
  done
  [ -n "$ari" ] && [ -n "$code_base" ] && [ -n "$shards" ] && [ -n "$out" ] || usage
  # Absolute and without a trailing "/.": the shards name documents by absolute path, and the
  # report takes those under the root as its own.
  [ -d "$root" ] || { echo "::error::No root directory $root"; return 1; }
  root=$(cd "$root" && pwd)

  local n
  n=$(find "$shards" -maxdepth 1 -type f -name '*.json' 2>/dev/null | wc -l)
  if [ "$n" -eq 0 ]; then
    echo "::error::No coverage shard in $shards: the run measured nothing (was CVC_ARI_COVERAGE set for it?)"
    return 1
  fi
  echo "$n shard file(s) in $shards ($(du -sh "$shards" | cut -f1))"

  mkdir -p "$out"
  out=$(cd "$out" && pwd)
  # The gated figure, strict (ACV-D3); then the same without --strict, for the gap between them.
  "$ari" coverage report --code-base "$code_base" --shards "$shards" --root "$root" \
    ${map[@]+"${map[@]}"} --strict --test-name ariadne_dsl \
    --lcov "$out/ari-coverage.info" --summary "$out/summary.md"
  "$ari" coverage report --code-base "$code_base" --shards "$shards" --root "$root" \
    ${map[@]+"${map[@]}"} --test-name ariadne_dsl_loose \
    --lcov "$out/ari-coverage-loose.info" --summary "$out/summary-loose.md"

  local strict loose
  strict=$(gated_percent "$out/summary.md")
  loose=$(gated_percent "$out/summary-loose.md")
  echo "Gated document %: ${strict:-n/a} % strict, ${loose:-n/a} % without --strict"

  if [ -n "$genhtml" ]; then
    # The lcov names files relative to --root, so genhtml reads the sources from there.
    # source/inconsistent/unmapped/category are warnings here, not errors: a document's lines have
    # no compiler's line table behind them (4.0.19's ari writes a predicate's BRDA on a line with
    # no DA, which genhtml files under "category"). And a pages-only fault must not hide the
    # figures: should genhtml still fail, the job goes on without the pages.
    if ! (cd "$root" && "$genhtml" "$out/ari-coverage.info" --output-directory "$out/html" \
      --title "$title" --legend --branch-coverage \
      --ignore-errors source,inconsistent,unmapped,category); then
      echo "::warning::genhtml could not render the pages; the lcov and the summaries are still in $out"
    fi
  fi

  if [ -n "${GITHUB_STEP_SUMMARY:-}" ]; then
    {
      # The report's summary under --title, a level down, and its per-file table folded away.
      awk -v title="$title" '
        NR == 1 && /^# / { print "## " title; next }
        /^\| File \|/ { print "<details><summary>Per file</summary>\n"; folded = 1 }
        folded && !/^\|/ { print "\n</details>"; folded = 0 }
        { print }
        END { if (folded) print "\n</details>" }
      ' "$out/summary.md"
      echo
      echo "Gated document % without --strict (program text written in more than one place credited to each place): ${loose:-n/a} %."
    } >> "$GITHUB_STEP_SUMMARY"
  fi
}

gate() {
  local summary="" min="${ARI_COVERAGE_MIN:-}"
  while [ $# -gt 0 ]; do
    case "$1" in
      --summary) summary="$2"; shift 2 ;;
      --min) min="$2"; shift 2 ;;
      *) echo "ci_lane.sh gate: unknown argument '$1'" >&2; usage ;;
    esac
  done
  [ -n "$summary" ] || usage
  local pct
  pct=$(gated_percent "$summary")
  if [ -z "$pct" ]; then
    echo "::error::Could not parse the gated document coverage from $summary"
    return 1
  fi
  local out="${GITHUB_STEP_SUMMARY:-/dev/null}"
  if [ -z "$min" ]; then
    echo "Ariadne document coverage: ${pct}% (report-only: ARI_COVERAGE_MIN is not set)" | tee -a "$out"
    return 0
  fi
  echo "Ariadne document coverage: ${pct}% (gate: >= ${min}%)" | tee -a "$out"
  if awk -v p="$pct" -v min="$min" 'BEGIN { exit !(p+0 < min+0) }'; then
    echo "::error::Ariadne document coverage ${pct}% is below the required ${min}%"
    return 1
  fi
  echo "Ariadne document coverage ${pct}% meets the ${min}% gate."
}

[ $# -ge 1 ] || usage
cmd="$1"
shift
case "$cmd" in
  report) report "$@" ;;
  gate) gate "$@" ;;
  -h | --help) usage ;;
  *) echo "ci_lane.sh: the command is 'report' or 'gate', not '$cmd'" >&2; usage ;;
esac

#!/usr/bin/env bash
# The Ariadne document and DSL coverage lane: its report and its gate (transfix/workstreams
# ariadne-coverage, ACV-6; docs/ARIADNE.md section 13, "Document coverage").
#
#   ci_lane.sh report --ari BIN --code-base FILE --shards DIR --out DIR
#                     [--root DIR] [--genhtml BIN] [--map FROM=TO]... [--title TEXT]
#                     [--allow-empty]
#   ci_lane.sh gate   --summary FILE [--min PCT]
#
# report: adds up the ari-coverage/1 shards that a run with CVC_ARI_COVERAGE=DIR (or a host's
#   --coverage DIR) wrote into --shards, over the code base, with `ari coverage report --strict`:
#   the gated figure is the strict one, so it never over-reports (ACV-D3). Into --out it writes
#     ari-coverage.txt    the plain-text report: the gated figure, then one row per file (path,
#                         area, lines covered/lines, document %), as summary.md has them;
#     ari-coverage.info   the lcov (strict), for genhtml;
#     summary.md          the report's Markdown summary (strict), which `gate` reads;
#     summary-loose.md    the same without --strict, for the strict/loose gap (ACV-D3);
#     html/               genhtml's pages, when --genhtml names it.
#   It prints ari-coverage.txt, and appends the summary to $GITHUB_STEP_SUMMARY when that is set.
#   A shard directory with no shard in it is an error: the run measured nothing. With
#   --allow-empty it is a warning instead, and the report lists every file of the code base at
#   0 %: for a repository whose CI runs no document yet, so its lane reads 0 % until it does.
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

# text_report SUMMARY LCOV TITLE LOOSE: ari-coverage.txt on stdout. Each file's document % is the
# summary's; its lines covered and lines are the lcov's, which the same report wrote, so they give
# that document % (a file where they disagree is a warning, and the summary's figure is the one
# printed). A file has a record per lcov test (TN:, ACV-8): what ran outside every test, which
# lists every line, then each test's, which lists only the lines that test ran. So its lines are
# read from the DA records and added up by line, as lcov adds a file's records up: a line is one
# line however many records list it, and covered when any record counted it. Adding up the
# records' LF and LH would count a line once per test that ran it. The totals are the lcov's sums
# over the summary's gated areas, then over every area, under the summary's own percentages.
text_report() {
  awk -F'|' -v title="$3" -v loose="$4" '
    function trim(s) { gsub(/^[ \t]+|[ \t]+$/, "", s); return s }
    function pct(h, f) { return f > 0 ? sprintf("%.1f %%", 100 * h / f) : "n/a" }
    FNR == 1 { part++ }
    part == 1 && /^\*\*Gated document %: / {
      s = $0; sub(/^\*\*Gated document %: /, "", s); sub(/\*\*.*/, "", s); gated_pct = s
      s = $0
      if (sub(/.*Over every area: /, "", s)) { sub(/\.?[ \t]*$/, "", s); every_pct = s }
      next
    }
    part == 1 && /^Warnings:/ { in_warn = 1; next }
    part == 1 && in_warn && /^- / { warn[++nwarn] = $0; next }
    part == 1 && /^\| Area \|/ { table = "area"; next }
    part == 1 && /^\| File \|/ {
      table = "file"
      for (i = 2; i < NF; i++) {
        h = trim($i)
        if (h == "Area") acol = i
        if (h == "Document %") dcol = i
      }
      next
    }
    part == 1 && table != "" && !/^\|/ { table = ""; next }
    part == 1 && /^\|[ -]*-/ { next }
    part == 1 && table == "area" { gated[trim($2)] = trim($3); next }
    part == 1 && table == "file" && acol && dcol {
      f = trim($2); order[++n] = f; area[f] = trim($acol); doc[f] = trim($dcol)
      # A document the report could not read has "not read: why" and no figures.
      if (trim($(acol + 1)) ~ /^not read/) { doc[f] = "not read"; unread[f] = 1; nunread++ }
      next
    }
    part == 2 && /^SF:/ { cur = substr($0, 4); lf[cur] += 0; lh[cur] += 0; next }
    part == 2 && /^DA:/ {
      # DA:<line>,<count>[,<checksum>]: the line is counted once, and covered once any record
      # counted it.
      split(substr($0, 4), d, ",")
      k = cur SUBSEP d[1]
      if (!(k in da)) { da[k] = 0; lf[cur]++ }
      if (da[k] == 0 && d[2] + 0 > 0) lh[cur]++
      da[k] += d[2]
      next
    }
    END {
      wf = length("File"); wa = length("Area"); wl = length("Lines")
      for (i = 1; i <= n; i++) {
        f = order[i]; lines[f] = (f in lf) ? lh[f] "/" lf[f] : "-"
        if (length(f) > wf) wf = length(f)
        if (length(area[f]) > wa) wa = length(area[f])
        if (length(lines[f]) > wl) wl = length(lines[f])
        if (f in unread) continue  # in no total, as in the headline of the summary
        all_h += lh[f]; all_f += lf[f]; all_n++
        if (gated[area[f]] == "yes") {
          g_h += lh[f]; g_f += lf[f]; g_n++
          if (!(area[f] in listed)) { listed[area[f]] = 1; g_areas = g_areas (g_areas == "" ? "" : ", ") area[f] }
        }
        if (!(f in unread) && doc[f] != pct(lh[f], lf[f])) { bad++; if (bad == 1) first_bad = f }
      }
      if (gated_pct == "") gated_pct = pct(g_h, g_f)
      if (every_pct == "") every_pct = pct(all_h, all_f)
      if (gated_pct != pct(g_h, g_f) || every_pct != pct(all_h, all_f)) bad_total = 1
      print title
      print ""
      printf "Gated document %%: %s (%d of %d lines, %d files; gated areas: %s)\n", gated_pct, g_h, g_f, g_n, (g_areas == "" ? "none" : g_areas)
      printf "Every area:       %s (%d of %d lines, %d files)\n", every_pct, all_h, all_f, all_n
      if (loose != "") printf "Gated document %% without --strict: %s %%\n", loose
      if (nunread) printf "Not read (in no total): %d file(s)\n", nunread
      print ""
      fmt = "%-" wf "s  %-" wa "s  %" wl "s  %10s\n"
      printf fmt, "File", "Area", "Lines", "Document %"
      for (i = 1; i <= n; i++) { f = order[i]; printf fmt, f, area[f], lines[f], doc[f] }
      if (nwarn) { print ""; print "Warnings:"; for (i = 1; i <= nwarn; i++) print warn[i] }
      if (bad) printf "::warning::ari-coverage.txt: %d file(s) whose lcov lines disagree with the summary'"'"'s Document %% (the first: %s)\n", bad, first_bad > "/dev/stderr"
      if (bad_total) print "::warning::ari-coverage.txt: the lcov'"'"'s totals disagree with the summary'"'"'s headline" > "/dev/stderr"
      if (n == 0) print "::warning::ari-coverage.txt: no per-file table in the summary" > "/dev/stderr"
    }
  ' "$1" "$2"
}

report() {
  local ari="" code_base="" shards="" out="" root="." genhtml="" title="Ariadne document coverage"
  local allow_empty=0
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
      --allow-empty) allow_empty=1; shift ;;
      *) echo "ci_lane.sh report: unknown argument '$1'" >&2; usage ;;
    esac
  done
  [ -n "$ari" ] && [ -n "$code_base" ] && [ -n "$shards" ] && [ -n "$out" ] || usage
  # Absolute and without a trailing "/.": the shards name documents by absolute path, and the
  # report takes those under the root as its own.
  [ -d "$root" ] || { echo "::error::No root directory $root"; return 1; }
  root=$(cd "$root" && pwd)

  local n=0
  # A missing directory holds no shard (and must not end the script through pipefail).
  [ ! -d "$shards" ] || n=$(find "$shards" -maxdepth 1 -type f -name '*.json' | wc -l)
  if [ "$n" -eq 0 ] && [ "$allow_empty" = 0 ]; then
    echo "::error::No coverage shard in $shards: the run measured nothing (was CVC_ARI_COVERAGE set for it?)"
    return 1
  elif [ "$n" -eq 0 ]; then
    # `ari coverage report` with no shard lists every file of the code base at 0 %.
    echo "::warning::No coverage shard in $shards (--allow-empty): every file of the code base reads 0 %"
    mkdir -p "$shards"
  else
    echo "$n shard file(s) in $shards ($(du -sh "$shards" | cut -f1))"
  fi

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

  text_report "$out/summary.md" "$out/ari-coverage.info" "$title" "$loose" > "$out/ari-coverage.txt"
  echo
  cat "$out/ari-coverage.txt"
  echo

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

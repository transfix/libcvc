/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// The document coverage report (doc_coverage.h coverage_report, `ari coverage report`): the
// shards' counts added up over a code base, each file walked statically (census_file) so a file
// no run loaded is in the denominator at 0 %. PLAN 2.4: a line is covered by the strongest rule
// for what starts on it: a DSL code form (the `dsl` layer; until a shard has it, the line is "not
// measured" and gets no DA record), else a realizable element realized, else an element read.
// Branches are UI predicates' arms and DSL decisions' arms; functions are the document's programs
// and its DSL functions (coverage_report.h). A code base's .sx scripts (cvc exec -f, ACV-3) are
// files of DSL text alone. coverage_command is `ari coverage` and `cvc coverage`.

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/core/app.h> // coverage_command's own
#include <cvc/state/state_exec/coverage_report.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string_view>
#include <tuple>

namespace cvc::ariadne {

namespace se = cvc::state_exec;

namespace {

std::string slashes(std::string s) {
  std::replace(s.begin(), s.end(), '\\', '/');
  return s;
}

// Whether `s` starts with `prefix`; without regard to case where file names have none.
bool starts_with_path(const std::string &s, const std::string &prefix) {
  if (s.size() < prefix.size())
    return false;
#if defined(_WIN32)
  for (std::size_t i = 0; i < prefix.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(s[i])) !=
        std::tolower(static_cast<unsigned char>(prefix[i])))
      return false;
  return true;
#else
  return s.compare(0, prefix.size(), prefix) == 0;
#endif
}

std::string normal_path(const std::string &p) {
  return slashes(std::filesystem::path(p).lexically_normal().generic_string());
}

// An absolute path as the loader records it: weakly canonical, so a root given through a link or
// a Windows short (8.3) name, such as a runner's C:/Users/RUNNER~1, matches the records.
std::string canonical_path(const std::string &p) {
  std::error_code ec;
  const std::filesystem::path c = std::filesystem::weakly_canonical(p, ec);
  return normal_path(ec || c.empty() ? p : c.string());
}

// The file a shard names, relative to the root ('/'-separated), or "" when it is outside it.
std::string relative_to_root(const std::string &file, const report_options &o,
                             const std::string &root) {
  std::string f = slashes(file);
  for (const auto &[from, to] : o.map) {
    const std::string fr = slashes(from);
    if (!fr.empty() && starts_with_path(f, fr)) {
      f = slashes(to) + f.substr(fr.size());
      break;
    }
  }
  if (f.empty())
    return f;
  const std::filesystem::path p(f);
  if (p.is_relative())
    return normal_path(f);
  const std::string a = canonical_path(f);
  const std::string r = root + '/';
  return a.size() > r.size() && starts_with_path(a, r) ? a.substr(r.size()) : std::string();
}

std::uint64_t counter(const se::coverage_sum::counters &c, const char *name) {
  const auto it = c.find(name);
  return it == c.end() ? 0 : it->second;
}

// What the shards counted in one file.
struct file_counts {
  using at = std::tuple<std::uint32_t, std::uint32_t, std::string>; // line, column, kind
  std::map<at, std::uint64_t> parsed, realized;
  std::map<std::pair<std::uint32_t, std::uint32_t>, std::array<std::uint64_t, 2>> predicates;
  struct program {
    std::uint64_t runs = 0, ok = 0, raised = 0, killed = 0, parked = 0;
  };
  std::map<std::pair<std::uint32_t, std::uint32_t>, program> programs;
  se::dsl_counts dsl;
};

// A document program, by its scalar's key path: init:, on: and on_*: (a widget's handlers, the
// residents), a tests: case, and a scripted case's run: step (`tests.<case>[i].run`). Not a
// predicate or a computed value, which never run as one: a script's wait: is a predicate.
bool is_program_key(const std::string &key_path) {
  if (key_path.rfind("tests.", 0) == 0) {
    const std::size_t step = key_path.find('[', 6);
    return step == std::string::npos ||
           (key_path.size() > 4 && key_path.compare(key_path.size() - 4, 4, ".run") == 0);
  }
  std::string last = key_path.substr(key_path.rfind('.') + 1);
  if (const std::size_t br = last.find('['); br != std::string::npos)
    last.resize(br);
  return last == "init" || last == "on" || last.rfind("on_", 0) == 0;
}

// ACV-8: the lcov test name (TN:) of test `name` of the document `file` (relative to the root
// when it is under it): both, with each character lcov would not take ([A-Za-z0-9_] only) as '_',
// joined by "__".
std::string test_name(const std::string &file, const std::string &name) {
  std::string tn = file + "__" + name;
  for (char &c : tn)
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_')
      c = '_';
  return tn;
}

// What the DSL text of `c` could count: each scalar's code forms, decisions and functions, where
// the file has them.
se::dsl_model dsl_model_of(const doc_census &c) {
  se::dsl_model m;
  for (const doc_scalar &s : c.scalars)
    m.add(s.text, s.origin);
  return m;
}

bool ends_with(const std::string &s, std::string_view end) {
  return s.size() > end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0;
}

// Whether `rel` is a state_exec script (cvc exec -f), not a document: a .sx file, or a .clew one
// (docs/CLEW.md).
bool is_script(const std::string &rel) { return ends_with(rel, ".sx") || ends_with(rel, ".clew"); }

// A script's model: its whole text, as cvc exec --coverage registers it, read as clew when the
// file is a .clew one (as cvc exec reads it). An error, or "".
std::string script_model(const std::string &path, se::dsl_model &m) {
  std::ifstream in(path, std::ios::binary);
  if (!in)
    return path + ": cannot read it";
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::string why;
  const se::text_dialect dialect =
      ends_with(path, ".clew") ? se::text_dialect::clew : se::text_dialect::sexp;
  if (!m.add(text, {path, 1, 1, se::source_style::none, ""}, &why, dialect))
    return path + ": " + why;
  return std::string();
}

std::string percent(std::size_t hit, std::size_t of) {
  if (of == 0)
    return "n/a";
  char b[32];
  std::snprintf(b, sizeof b, "%.1f %%", 100.0 * static_cast<double>(hit) / static_cast<double>(of));
  return b;
}

std::string ratio(std::size_t hit, std::size_t of) {
  return std::to_string(hit) + "/" + std::to_string(of);
}

struct totals {
  std::size_t files = 0, elements = 0, parsed = 0, realizable = 0, realized = 0, lines = 0,
              lines_hit = 0, branches = 0, branches_hit = 0, functions = 0, functions_hit = 0,
              programs = 0, programs_run = 0;
  void add(const file_figures &f) {
    ++files;
    elements += f.elements;
    parsed += f.parsed;
    realizable += f.realizable;
    realized += f.realized;
    lines += f.lines;
    lines_hit += f.lines_hit;
    branches += f.branches;
    branches_hit += f.branches_hit;
    functions += f.functions;
    functions_hit += f.functions_hit;
    programs += f.programs;
    programs_run += f.programs_run;
  }
};

} // namespace

coverage_report_result coverage_report(cvc::app &app, const code_base &cb,
                                       const se::coverage_sum &sum, const report_options &opts) {
  coverage_report_result out;
  out.shards = sum.shards();
  out.unmapped = sum.unmapped();
  out.anonymous = sum.anonymous();
  std::error_code ec;
  std::string root =
      canonical_path(std::filesystem::absolute(opts.root.empty() ? "." : opts.root, ec).string());
  while (root.size() > 1 && root.back() == '/')
    root.pop_back();

  // The shards' counts, by the file each names, relative to the root: the totals, and (ACV-8)
  // each test's part of them and what ran outside every test.
  std::set<std::string> outside;
  std::map<std::string, std::string> rel_of; // each file a shard names, looked up once
  const auto rel_file = [&](const std::string &file) -> const std::string & {
    auto [it, fresh] = rel_of.try_emplace(file);
    if (fresh)
      it->second = relative_to_root(file, opts, root);
    return it->second;
  };
  using layer_of = std::function<const se::coverage_sum::layer &(const char *)>;
  const auto counts_by_file = [&](const layer_of &layer) {
    std::map<std::string, file_counts> by_file;
    const auto file_of = [&](const se::coverage_record_key &k) -> file_counts * {
      const std::string &rel = rel_file(k.file);
      if (rel.empty()) {
        outside.insert(k.file);
        return nullptr;
      }
      return &by_file[rel];
    };
    for (const auto &[k, c] : layer("parse"))
      if (file_counts *f = file_of(k))
        f->parsed[{k.line, k.column, k.kind}] += counter(c, "parsed");
    for (const auto &[k, c] : layer("runtime")) {
      file_counts *f = file_of(k);
      if (!f)
        continue;
      if (k.kind == "predicate") {
        auto &arms = f->predicates[{k.line, k.column}];
        arms[0] += counter(c, "true");
        arms[1] += counter(c, "false");
      } else if (k.kind == "program") {
        if (opts.strict && k.shared)
          continue; // ACV-D3: written in more than one place, so credited to none
        file_counts::program &p = f->programs[{k.line, k.column}];
        p.runs += counter(c, "runs");
        p.ok += counter(c, "ok");
        p.raised += counter(c, "raised");
        p.killed += counter(c, "killed");
        p.parked += counter(c, "parked");
      } else {
        f->realized[{k.line, k.column, k.kind}] += counter(c, "realized");
      }
    }
    for (const auto &[k, c] : layer("dsl")) {
      if (opts.strict && k.shared)
        continue; // ACV-D3, as a program's counts
      if (file_counts *f = file_of(k))
        f->dsl.add(k, c);
    }
    return by_file;
  };
  const std::map<std::string, file_counts> by_file = counts_by_file(
      [&](const char *name) -> const se::coverage_sum::layer & { return sum.get(name); });
  const bool dsl_measured = sum.has_layer("dsl");

  // ACV-8: each test's part, under its lcov test name, and the totals less every test's part.
  const se::coverage_sum::layer no_records;
  const auto in = [&no_records](const se::coverage_sum::layers &layers,
                                const char *name) -> const se::coverage_sum::layer & {
    const auto it = layers.find(name);
    return it == layers.end() ? no_records : it->second;
  };
  std::vector<std::pair<std::string, std::map<std::string, file_counts>>> by_test;
  std::map<std::string, file_counts> untested; // what ran outside every test
  if (!sum.tests().empty()) {
    se::coverage_sum::layers rest;
    for (const char *name : {"parse", "runtime", "dsl"})
      rest[name] = sum.get(name);
    for (const auto &[key, layers] : sum.tests()) {
      by_test.emplace_back(
          test_name(rel_file(key.file).empty() ? key.file : rel_file(key.file), key.name),
          counts_by_file([&](const char *name) -> const se::coverage_sum::layer & {
            return in(layers, name);
          }));
      for (const auto &[name, l] : layers) {
        se::coverage_sum::layer &r = rest[name];
        for (const auto &[k, c] : l) {
          const auto it = r.find(k);
          if (it == r.end())
            continue;
          for (const auto &[counter, n] : c) {
            std::uint64_t &left = it->second[counter];
            left = left > n ? left - n : 0;
          }
        }
      }
    }
    untested = counts_by_file(
        [&](const char *name) -> const se::coverage_sum::layer & { return in(rest, name); });
  }
  out.tests = sum.tests().size();

  std::ostringstream lcov;
  // Each area's documents and, ACV-3, its state_exec scripts (cvc exec -f), .sx and .clew
  // (docs/CLEW.md), in one sorted list.
  std::vector<std::vector<std::string>> areas = code_base_files(cb, root);
  for (const char *extension : {".sx", ".clew"}) {
    const std::vector<std::vector<std::string>> scripts = code_base_files(cb, root, extension);
    for (std::size_t a = 0; a < areas.size() && a < scripts.size(); ++a)
      areas[a].insert(areas[a].end(), scripts[a].begin(), scripts[a].end());
  }
  for (std::vector<std::string> &files : areas)
    std::sort(files.begin(), files.end());
  std::set<std::string> in_code_base;
  const file_counts none;
  const auto counts_of = [&none](const std::map<std::string, file_counts> &m,
                                 const std::string &rel) -> const file_counts & {
    const auto it = m.find(rel);
    return it == m.end() ? none : it->second;
  };
  for (std::size_t a = 0; a < areas.size(); ++a) {
    for (const std::string &rel : areas[a]) {
      in_code_base.insert(rel);
      file_figures fig;
      fig.file = rel;
      fig.area = cb.areas[a].name;
      fig.gated = cb.areas[a].gated;
      fig.dsl_measured = dsl_measured;
      // A document is walked as the loader reads it; a script (.sx, .clew) is DSL text alone, its
      // forms where the file has them.
      const bool script = is_script(rel);
      std::string error;
      const doc_census census = script ? doc_census{} : census_file(app, root + "/" + rel);
      se::dsl_model model;
      if (script)
        error = script_model(root + "/" + rel, model);
      else if (census.error.empty())
        model = dsl_model_of(census);
      else
        error = census.error;
      if (!error.empty()) {
        fig.error = error;
        out.warnings.push_back(error);
        out.files.push_back(std::move(fig));
        continue;
      }
      const auto get = [](const auto &m, const auto &key) -> std::uint64_t {
        const auto it = m.find(key);
        return it == m.end() ? 0 : it->second;
      };

      // What one lcov record of the file says, from some counts: the totals (which give the
      // figures), what ran outside every test, or one test's part.
      struct prog {
        std::uint32_t line = 0;
        std::string name;
        file_counts::program c;
      };
      struct section {
        std::map<std::uint32_t, std::uint64_t> da;
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::array<std::uint64_t, 2>> preds;
        se::dsl_lcov dsl;
        std::vector<prog> progs;
      };
      const auto section_of = [&](const file_counts &fc, file_figures *fig) {
        section s;
        // Elements, and each line's count by the strongest rule an element on it gives.
        struct line_state {
          bool realizable = false;
          std::uint64_t n = 0;
        };
        std::map<std::uint32_t, line_state> lines;
        for (const doc_element &e : census.elements) {
          const file_counts::at key{e.line, e.column, to_string(e.kind)};
          const std::uint64_t p = get(fc.parsed, key);
          if (fig) {
            ++fig->elements;
            fig->parsed += p > 0 ? 1 : 0;
          }
          line_state &l = lines[e.line];
          if (realizable(e.kind)) {
            const std::uint64_t r = get(fc.realized, key);
            if (fig) {
              ++fig->realizable;
              fig->realized += r > 0 ? 1 : 0;
            }
            l.n = l.realizable ? std::max(l.n, r) : r;
            l.realizable = true;
          } else if (!l.realizable) {
            l.n = std::max(l.n, p);
          }
        }
        // DSL text: its lines, decisions and functions, each counted only once a shard measured
        // it.
        s.dsl = se::dsl_report(model, fc.dsl);
        for (const auto &[line, l] : lines)
          if (!s.dsl.lines.count(line))
            s.da[line] = l.n;
        if (dsl_measured)
          for (const auto &[line, n] : s.dsl.lines)
            s.da[line] = n;
        // Predicates: two arms each, the census's and any a run counted that it did not list.
        for (const doc_coverage::predicate_place &p : census.predicates)
          s.preds[{p.line, p.column}] = {0, 0};
        for (const auto &[at, arms] : fc.predicates)
          s.preds[at] = arms;
        // Programs: the document's, by where their text starts.
        for (const doc_scalar &sc : census.scalars) {
          if (!is_program_key(sc.key_path))
            continue;
          prog p;
          p.line = sc.origin.line;
          p.name = sc.key_path;
          if (const auto it = fc.programs.find({sc.origin.line, sc.origin.column});
              it != fc.programs.end())
            p.c = it->second;
          s.progs.push_back(std::move(p));
        }
        if (!fig)
          return s;
        fig->dsl_lines = s.dsl.lines.size();
        for (const auto &[line, n] : s.da) {
          ++fig->lines;
          fig->lines_hit += n > 0 ? 1 : 0;
        }
        fig->branches = s.preds.size() * 2;
        for (const auto &[at, arms] : s.preds)
          fig->branches_hit += (arms[0] > 0 ? 1 : 0) + (arms[1] > 0 ? 1 : 0);
        if (dsl_measured) {
          for (const se::dsl_lcov::branch &b : s.dsl.branches)
            for (const std::uint64_t n : b.arms) {
              ++fig->branches;
              fig->branches_hit += n > 0 ? 1 : 0;
            }
          fig->functions = s.dsl.functions.size();
          for (const se::dsl_lcov::function &f : s.dsl.functions)
            fig->functions_hit += f.calls > 0 ? 1 : 0;
        }
        for (const prog &p : s.progs) {
          ++fig->programs;
          fig->programs_run += p.c.runs > 0 ? 1 : 0;
          fig->raised += p.c.raised;
          fig->killed += p.c.killed;
          fig->parked += p.c.parked;
        }
        return s;
      };

      // A section as an lcov record under test name `tn`. With `ran_only` (a test's part), only
      // what ran: what no test ran is said once, in the record of what ran outside them, and lcov
      // adds a file's records up across test names. Block numbers are the same in every record.
      const auto write = [&](const section &s, const std::string &tn, bool ran_only) {
        std::ostringstream fn, br, da;
        std::size_t fnf = 0, fnh = 0, brf = 0, brh = 0, lf = 0, lh = 0;
        // The document's programs, then its DSL functions (once measured).
        std::vector<std::pair<std::uint32_t, std::string>> names;
        std::vector<std::pair<std::uint64_t, std::string>> calls;
        for (const prog &p : s.progs)
          if (!ran_only || p.c.runs > 0) {
            names.emplace_back(p.line, p.name);
            calls.emplace_back(p.c.runs, p.name);
          }
        if (dsl_measured)
          for (const se::dsl_lcov::function &f : s.dsl.functions)
            if (!ran_only || f.calls > 0) {
              names.emplace_back(f.line, f.name);
              calls.emplace_back(f.calls, f.name);
            }
        for (const auto &[line, name] : names)
          fn << "FN:" << line << ',' << name << '\n';
        for (const auto &[n, name] : calls) {
          fn << "FNDA:" << n << ',' << name << '\n';
          ++fnf;
          fnh += n > 0 ? 1 : 0;
        }
        std::size_t block = 0;
        const auto arm = [&](std::uint32_t line, std::size_t a, bool seen, std::uint64_t n) {
          br << "BRDA:" << line << ',' << block << ',' << a << ',';
          if (seen)
            br << n;
          else
            br << '-';
          br << '\n';
          ++brf;
          brh += seen && n > 0 ? 1 : 0;
        };
        for (const auto &[at, arms] : s.preds) {
          const bool seen = arms[0] + arms[1] > 0;
          if (seen || !ran_only)
            for (std::size_t a = 0; a < 2; ++a)
              arm(at.first, a, seen, arms[a]);
          ++block;
        }
        if (dsl_measured)
          for (const se::dsl_lcov::branch &b : s.dsl.branches) {
            if (b.reached || !ran_only)
              for (std::size_t a = 0; a < b.arms.size(); ++a)
                arm(b.line, a, b.reached, b.arms[a]);
            ++block;
          }
        for (const auto &[line, n] : s.da)
          if (!ran_only || n > 0) {
            da << "DA:" << line << ',' << n << '\n';
            ++lf;
            lh += n > 0 ? 1 : 0;
          }
        if (ran_only && fnf + brf + lf == 0)
          return; // the test ran nothing of the file
        lcov << "TN:" << tn << '\n' << "SF:" << rel << '\n';
        lcov << fn.str() << "FNF:" << fnf << '\n' << "FNH:" << fnh << '\n';
        lcov << br.str() << "BRF:" << brf << '\n' << "BRH:" << brh << '\n';
        lcov << da.str() << "LF:" << lf << '\n' << "LH:" << lh << '\n' << "end_of_record\n";
      };

      const section total = section_of(counts_of(by_file, rel), &fig);
      if (by_test.empty()) {
        write(total, opts.test_name, false);
      } else {
        write(section_of(counts_of(untested, rel), nullptr), opts.test_name, false);
        for (const auto &[tn, counts] : by_test)
          if (const auto it = counts.find(rel); it != counts.end())
            write(section_of(it->second, nullptr), tn, true);
      }
      out.files.push_back(std::move(fig));
    }
  }
  out.lcov = lcov.str();

  // What the shards name that the report leaves out: files outside the root, and the root's files
  // that are in no area (an excluded test document is left out without a word).
  std::size_t unmatched = 0;
  std::string some;
  for (const auto &[rel, fc] : by_file) {
    if (in_code_base.count(rel) || code_base_area(cb, rel) >= 0)
      continue;
    bool excluded = false;
    for (const std::string &g : cb.exclude)
      excluded = excluded || glob_match(g, rel);
    if (excluded)
      continue;
    if (unmatched++ < 5)
      some += (some.empty() ? "" : ", ") + rel;
  }
  if (unmatched)
    out.warnings.push_back(std::to_string(unmatched) +
                           " file(s) the shards name are in no area of the code base: " + some +
                           (unmatched > 5 ? ", ..." : ""));
  if (!outside.empty())
    out.warnings.push_back(std::to_string(outside.size()) +
                           " file(s) the shards name are outside " + root +
                           " (a --map rewrites an installed path): " + *outside.begin() +
                           (outside.size() > 1 ? ", ..." : ""));
  if (sum.shards() == 0)
    out.warnings.push_back("no shards: every file is at 0 %");

  // The summary: the gated figure first, then each area and each file.
  std::ostringstream md;
  totals gated, all;
  std::map<std::string, totals> per_area;
  for (const file_figures &f : out.files) {
    if (!f.error.empty())
      continue;
    all.add(f);
    per_area[f.area].add(f);
    if (f.gated)
      gated.add(f);
  }
  md << "# Document coverage\n\n";
  md << "**Gated document %: " << percent(gated.lines_hit, gated.lines) << "** (" << gated.lines_hit
     << " of " << gated.lines << " lines, " << gated.files
     << " files). Over every area: " << percent(all.lines_hit, all.lines) << ".\n\n";
  md << "Shards: " << out.shards;
  if (!sum.hosts().empty()) {
    md << " (";
    bool first = true;
    for (const auto &[host, n] : sum.hosts()) {
      md << (first ? "" : ", ") << host << ' ' << n;
      first = false;
    }
    md << ")";
  }
  md << ". Unmapped: " << out.unmapped << ". Anonymous: " << out.anonymous << ".";
  if (out.tests)
    md << " Tests: " << out.tests << ", each its own lcov test (TN:).";
  md << (opts.strict ? " Strict: text written in more than one place is credited to none." : "");
  md << "\n\n";
  md << "DSL lines: "
     << (dsl_measured ? "measured."
                      : "not measured (no shard has the DSL layer): no DA record, so neither "
                        "covered nor uncovered, and no DSL branch or function.")
     << "\n\n";
  md << "| Area | Gated | Files | Parsed % | Realized % | Document % | Branches | Functions | "
        "Programs run |\n";
  md << "|---|---|---|---|---|---|---|---|---|\n";
  for (const code_base::area &a : cb.areas) {
    const auto it = per_area.find(a.name);
    const totals t = it == per_area.end() ? totals{} : it->second;
    md << "| " << a.name << " | " << (a.gated ? "yes" : "no") << " | " << t.files << " | "
       << percent(t.parsed, t.elements) << " | " << percent(t.realized, t.realizable) << " | "
       << percent(t.lines_hit, t.lines) << " | " << ratio(t.branches_hit, t.branches) << " | "
       << ratio(t.functions_hit, t.functions) << " | " << ratio(t.programs_run, t.programs)
       << " |\n";
  }
  md << "\n| File | Area | Parsed % | Realized % | Document % | DSL lines | Branches | Functions "
        "| Programs run | Raised | Killed | Parked |\n";
  md << "|---|---|---|---|---|---|---|---|---|---|---|---|\n";
  for (const file_figures &f : out.files) {
    if (!f.error.empty()) {
      md << "| " << f.file << " | " << f.area << " | not read: " << f.error
         << " | | | | | | | | | |\n";
      continue;
    }
    md << "| " << f.file << " | " << f.area << " | " << percent(f.parsed, f.elements) << " | "
       << percent(f.realized, f.realizable) << " | " << percent(f.lines_hit, f.lines) << " | "
       << f.dsl_lines << (f.dsl_measured ? "" : " (not measured)") << " | "
       << ratio(f.branches_hit, f.branches) << " | " << ratio(f.functions_hit, f.functions) << " | "
       << ratio(f.programs_run, f.programs) << " | " << f.raised << " | " << f.killed << " | "
       << f.parked << " |\n";
  }
  if (!out.warnings.empty()) {
    md << "\nWarnings:\n\n";
    for (const std::string &w : out.warnings)
      md << "- " << w << '\n';
  }
  out.summary = md.str();
  return out;
}

int coverage_command(const std::vector<std::string> &args, const std::string &program) {
  const std::string me = program + " coverage report";
  const auto usage = [&program](int code) {
    std::FILE *out = code ? stderr : stdout;
    std::fprintf(out,
                 "usage: %s coverage report --code-base FILE --shards DIR --lcov OUT.info\n"
                 "       [--summary OUT.md] [--map FROM=TO]... [--strict] [--root DIR]\n"
                 "       [--test-name NAME]\n",
                 program.c_str());
    std::fprintf(
        out,
        "\n"
        "Adds up the shards in DIR (written by ari test --coverage DIR, cvc exec --coverage\n"
        "DIR, or any host run with CVC_ARI_COVERAGE=DIR) over the code base's .ari documents\n"
        "and .sx scripts under --root (default: here), each file read as a run reads it, so a\n"
        "file no run loaded counts at 0 %%. lcov: DA for each line an element starts on\n"
        "(realized, for a widget, a scene node, a mount, a data: entry; read, for the rest;\n"
        "for a DSL code form, run), BRDA for each UI predicate's truthy and falsy arms and\n"
        "each DSL decision's arms, FN/FNDA for each document program and each DSL function.\n"
        "DSL lines, branches and functions are not measured until a shard has the DSL layer.\n"
        "--map rewrites the files the shards name (an installed path to the source path);\n"
        "--strict credits no program whose text is written in more than one place. The\n"
        "summary leads with the gated areas' document %%. When the shards counted tests (ari\n"
        "test), each file has a record under --test-name for what ran outside every test, then\n"
        "one per test that ran any of it (TN: <document>__<test>), with what that test ran.\n");
    return code;
  };
  if (!args.empty() && (args[0] == "-h" || args[0] == "--help"))
    return usage(0);
  if (args.empty() || args[0] != "report") {
    std::fprintf(stderr, "%s coverage: the command is 'report'\n", program.c_str());
    return usage(2);
  }
  std::string code_base_file, shards, lcov, summary, root, test_name;
  std::vector<std::pair<std::string, std::string>> map;
  bool strict = false;
  for (std::size_t i = 1; i < args.size(); ++i) {
    std::string a = args[i], v;
    bool has_value = false;
    if (const std::size_t eq = a.find('='); a.rfind("--", 0) == 0 && eq != std::string::npos) {
      v = a.substr(eq + 1);
      a.resize(eq);
      has_value = true;
    }
    if (a == "-h" || a == "--help")
      return usage(0);
    if (a == "--strict") {
      strict = true;
      continue;
    }
    if (a != "--code-base" && a != "--shards" && a != "--lcov" && a != "--summary" &&
        a != "--map" && a != "--root" && a != "--test-name") {
      std::fprintf(stderr, "%s: unknown argument '%s'\n", me.c_str(), a.c_str());
      return usage(2);
    }
    if (!has_value) {
      if (i + 1 >= args.size()) {
        std::fprintf(stderr, "%s: %s needs a value\n", me.c_str(), a.c_str());
        return usage(2);
      }
      v = args[++i];
    }
    if (a == "--map") {
      const std::size_t eq = v.find('=');
      if (eq == std::string::npos || eq == 0) {
        std::fprintf(stderr, "%s: --map is FROM=TO, not '%s'\n", me.c_str(), v.c_str());
        return usage(2);
      }
      map.emplace_back(v.substr(0, eq), v.substr(eq + 1));
    } else {
      (a == "--code-base" ? code_base_file
       : a == "--shards"  ? shards
       : a == "--lcov"    ? lcov
       : a == "--summary" ? summary
       : a == "--root"    ? root
                          : test_name) = v;
    }
  }
  if (code_base_file.empty() || shards.empty() || lcov.empty()) {
    std::fprintf(stderr, "%s: --code-base, --shards and --lcov are needed\n", me.c_str());
    return usage(2);
  }
  std::ifstream in(code_base_file, std::ios::binary);
  if (!in) {
    std::fprintf(stderr, "%s: cannot read %s\n", me.c_str(), code_base_file.c_str());
    return 1;
  }
  const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  code_base cb;
  std::string why;
  if (!parse_code_base(text, cb, &why)) {
    std::fprintf(stderr, "%s: %s: %s\n", me.c_str(), code_base_file.c_str(), why.c_str());
    return 1;
  }
  if (!std::filesystem::is_directory(shards)) {
    std::fprintf(stderr, "%s: no directory %s\n", me.c_str(), shards.c_str());
    return 1;
  }
  std::vector<std::string> errors;
  se::coverage_sum sum;
  for (const se::coverage_file &f : se::read_shards(shards, &errors))
    sum.add(f);
  for (const std::string &e : errors)
    std::fprintf(stderr, "%s: warning: %s\n", me.c_str(), e.c_str());
  // The report reads the documents with an app of its own, which counts nothing: a variable left
  // set by the run it reports on would have it write a shard into what it reads.
  set_coverage_env(std::string());
  cvc::app app;
  report_options ro;
  ro.root = root;
  ro.map = std::move(map);
  ro.strict = strict;
  ro.test_name = test_name;
  const coverage_report_result r = coverage_report(app, cb, sum, ro);
  for (const std::string &w : r.warnings)
    std::fprintf(stderr, "%s: warning: %s\n", me.c_str(), w.c_str());
  const auto write = [&me](const std::string &path, const std::string &body) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    f << body;
    f.close();
    if (!f) {
      std::fprintf(stderr, "%s: cannot write %s\n", me.c_str(), path.c_str());
      return false;
    }
    return true;
  };
  if (!write(lcov, r.lcov) || (!summary.empty() && !write(summary, r.summary)))
    return 1;
  std::size_t lines = 0, hit = 0;
  for (const file_figures &f : r.files)
    if (f.gated && f.error.empty()) {
      lines += f.lines;
      hit += f.lines_hit;
    }
  std::printf("%s: %zu shard(s), %zu file(s); gated document %%: %.1f %% (%zu of %zu lines)\n",
              me.c_str(), r.shards, r.files.size(),
              lines ? 100.0 * static_cast<double>(hit) / static_cast<double>(lines) : 0.0, hit,
              lines);
  return 0;
}

} // namespace cvc::ariadne

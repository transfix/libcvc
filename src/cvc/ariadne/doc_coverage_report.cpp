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
// and its DSL functions (coverage_report.h).

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/state/state_exec/coverage_report.h>
#include <filesystem>
#include <map>
#include <set>
#include <sstream>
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
// residents), and a tests: case. Not a predicate or a computed value, which never run as one.
bool is_program_key(const std::string &key_path) {
  if (key_path.rfind("tests.", 0) == 0)
    return true;
  std::string last = key_path.substr(key_path.rfind('.') + 1);
  if (const std::size_t br = last.find('['); br != std::string::npos)
    last.resize(br);
  return last == "init" || last == "on" || last.rfind("on_", 0) == 0;
}

// What the DSL text of `c` could count: each scalar's code forms, decisions and functions, where
// the file has them.
se::dsl_model dsl_model_of(const doc_census &c) {
  se::dsl_model m;
  for (const doc_scalar &s : c.scalars)
    m.add(s.text, s.origin);
  return m;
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

  // The shards' counts, by the file each names, relative to the root.
  std::map<std::string, file_counts> by_file;
  std::set<std::string> outside;
  std::map<std::string, std::string> rel_of; // each file a shard names, looked up once
  const auto file_of = [&](const se::coverage_record_key &k) -> file_counts * {
    auto [it, fresh] = rel_of.try_emplace(k.file);
    if (fresh)
      it->second = relative_to_root(k.file, opts, root);
    const std::string &rel = it->second;
    if (rel.empty()) {
      outside.insert(k.file);
      return nullptr;
    }
    return &by_file[rel];
  };
  for (const auto &[k, c] : sum.get("parse"))
    if (file_counts *f = file_of(k))
      f->parsed[{k.line, k.column, k.kind}] += counter(c, "parsed");
  for (const auto &[k, c] : sum.get("runtime")) {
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
  const bool dsl_measured = sum.has_layer("dsl");
  for (const auto &[k, c] : sum.get("dsl")) {
    if (opts.strict && k.shared)
      continue; // ACV-D3, as a program's counts
    if (file_counts *f = file_of(k))
      f->dsl.add(k, c);
  }

  std::ostringstream lcov;
  const std::vector<std::vector<std::string>> areas = code_base_files(cb, root);
  std::set<std::string> in_code_base;
  const file_counts none;
  for (std::size_t a = 0; a < areas.size(); ++a) {
    for (const std::string &rel : areas[a]) {
      in_code_base.insert(rel);
      file_figures fig;
      fig.file = rel;
      fig.area = cb.areas[a].name;
      fig.gated = cb.areas[a].gated;
      fig.dsl_measured = dsl_measured;
      const doc_census census = census_file(app, root + "/" + rel);
      if (!census.error.empty()) {
        fig.error = census.error;
        out.warnings.push_back(census.error);
        out.files.push_back(std::move(fig));
        continue;
      }
      const auto found = by_file.find(rel);
      const file_counts &fc = found == by_file.end() ? none : found->second;
      const auto get = [](const auto &m, const auto &key) -> std::uint64_t {
        const auto it = m.find(key);
        return it == m.end() ? 0 : it->second;
      };

      // Elements, and each line's count by the strongest rule an element on it gives.
      struct line_state {
        bool realizable = false;
        std::uint64_t n = 0;
      };
      std::map<std::uint32_t, line_state> lines;
      for (const doc_element &e : census.elements) {
        const file_counts::at key{e.line, e.column, to_string(e.kind)};
        const std::uint64_t p = get(fc.parsed, key);
        ++fig.elements;
        fig.parsed += p > 0 ? 1 : 0;
        line_state &l = lines[e.line];
        if (realizable(e.kind)) {
          const std::uint64_t r = get(fc.realized, key);
          ++fig.realizable;
          fig.realized += r > 0 ? 1 : 0;
          l.n = l.realizable ? std::max(l.n, r) : r;
          l.realizable = true;
        } else if (!l.realizable) {
          l.n = std::max(l.n, p);
        }
      }
      // DSL text: its lines, decisions and functions, each counted only once a shard measured it.
      const se::dsl_lcov dsl = se::dsl_report(dsl_model_of(census), fc.dsl);
      fig.dsl_lines = dsl.lines.size();
      std::map<std::uint32_t, std::uint64_t> da;
      for (const auto &[line, l] : lines)
        if (!dsl.lines.count(line))
          da[line] = l.n;
      if (dsl_measured)
        for (const auto &[line, n] : dsl.lines)
          da[line] = n;
      for (const auto &[line, n] : da) {
        ++fig.lines;
        fig.lines_hit += n > 0 ? 1 : 0;
      }

      // Predicates: two arms each, the census's and any a run counted that it did not list.
      std::map<std::pair<std::uint32_t, std::uint32_t>, std::array<std::uint64_t, 2>> preds;
      for (const doc_coverage::predicate_place &p : census.predicates)
        preds[{p.line, p.column}] = {0, 0};
      for (const auto &[at, arms] : fc.predicates)
        preds[at] = arms;
      fig.branches = preds.size() * 2;
      for (const auto &[at, arms] : preds)
        fig.branches_hit += (arms[0] > 0 ? 1 : 0) + (arms[1] > 0 ? 1 : 0);
      if (dsl_measured) {
        for (const se::dsl_lcov::branch &b : dsl.branches)
          for (const std::uint64_t n : b.arms) {
            ++fig.branches;
            fig.branches_hit += n > 0 ? 1 : 0;
          }
        fig.functions = dsl.functions.size();
        for (const se::dsl_lcov::function &f : dsl.functions)
          fig.functions_hit += f.calls > 0 ? 1 : 0;
      }

      // Programs: the document's, by where their text starts.
      struct prog {
        std::uint32_t line = 0;
        std::string name;
        file_counts::program c;
      };
      std::vector<prog> progs;
      for (const doc_scalar &s : census.scalars) {
        if (!is_program_key(s.key_path))
          continue;
        prog p;
        p.line = s.origin.line;
        p.name = s.key_path;
        if (const auto it = fc.programs.find({s.origin.line, s.origin.column});
            it != fc.programs.end())
          p.c = it->second;
        ++fig.programs;
        fig.programs_run += p.c.runs > 0 ? 1 : 0;
        fig.raised += p.c.raised;
        fig.killed += p.c.killed;
        fig.parked += p.c.parked;
        progs.push_back(std::move(p));
      }

      lcov << "TN:" << opts.test_name << '\n' << "SF:" << rel << '\n';
      // The document's programs, then its DSL functions (once measured).
      const std::vector<se::dsl_lcov::function> no_functions;
      const std::vector<se::dsl_lcov::function> &fns = dsl_measured ? dsl.functions : no_functions;
      std::size_t fnh = 0;
      for (const prog &p : progs)
        lcov << "FN:" << p.line << ',' << p.name << '\n';
      for (const se::dsl_lcov::function &f : fns)
        lcov << "FN:" << f.line << ',' << f.name << '\n';
      for (const prog &p : progs) {
        lcov << "FNDA:" << p.c.runs << ',' << p.name << '\n';
        fnh += p.c.runs > 0 ? 1 : 0;
      }
      for (const se::dsl_lcov::function &f : fns) {
        lcov << "FNDA:" << f.calls << ',' << f.name << '\n';
        fnh += f.calls > 0 ? 1 : 0;
      }
      lcov << "FNF:" << progs.size() + fns.size() << '\n' << "FNH:" << fnh << '\n';
      std::size_t block = 0;
      for (const auto &[at, arms] : preds) {
        const bool seen = arms[0] + arms[1] > 0;
        for (int arm = 0; arm < 2; ++arm) {
          lcov << "BRDA:" << at.first << ',' << block << ',' << arm << ',';
          if (seen)
            lcov << arms[arm];
          else
            lcov << '-';
          lcov << '\n';
        }
        ++block;
      }
      if (dsl_measured)
        for (const se::dsl_lcov::branch &b : dsl.branches) {
          for (std::size_t arm = 0; arm < b.arms.size(); ++arm) {
            lcov << "BRDA:" << b.line << ',' << block << ',' << arm << ',';
            if (b.reached)
              lcov << b.arms[arm];
            else
              lcov << '-';
            lcov << '\n';
          }
          ++block;
        }
      lcov << "BRF:" << fig.branches << '\n' << "BRH:" << fig.branches_hit << '\n';
      for (const auto &[line, n] : da)
        lcov << "DA:" << line << ',' << n << '\n';
      lcov << "LF:" << fig.lines << '\n' << "LH:" << fig.lines_hit << '\n' << "end_of_record\n";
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

} // namespace cvc::ariadne

// DSL coverage reports (coverage_report.h): the static model of DSL text, the `dsl` layer's counts
// for one file, and the two as lcov counts them.

#include <algorithm>
#include <cstdlib>
#include <cvc/core/config.h> // CVC_VERSION_STRING, the shard's version
#include <cvc/state/state_exec/coverage_report.h>
#include <cvc/state/state_exec/parser.h>
#include <exception>
#include <optional>

namespace cvc::state_exec {

bool dsl_model::add(const std::string &text, const source_origin &origin, std::string *error,
                    text_dialect dialect) {
  coverage_registry reg; // the text's own, so that its lists are keyed as a run keys them
  parse_options po;
  po.dialect = dialect;
  po.coverage = &reg;
  po.origin = reg.add_origin(origin);
  try {
    (void)parse_all(text, po);
  } catch (const std::exception &e) {
    if (error)
      *error = e.what();
    return false; // text that does not parse is no form: its loader says so where it reads it
  }
  if (reg.programs() == 0)
    return true;
  const std::size_t p = reg.programs() - 1;
  const auto at_of = [&](std::uint32_t list) -> std::optional<file_at> {
    const std::vector<coverage_key> keys = reg.keys_of(p, list);
    if (keys.empty() || keys[0].line == 0)
      return std::nullopt;
    return file_at{keys[0].line, keys[0].column};
  };
  for (const coverage_registry::list_info &l : reg.lists(p)) {
    const std::optional<file_at> at = at_of(l.index);
    if (!at)
      continue;
    if (l.cls.kind == list_kind::code || l.cls.kind == list_kind::macro_template)
      forms.insert(*at);
    if (l.cls.arms > 0)
      decisions[*at] = l.cls.arms;
  }
  for (const coverage_registry::function_info &f : reg.functions(p))
    if (const std::optional<file_at> at = at_of(f.form))
      functions.emplace(*at, f.name);
  return true;
}

void dsl_counts::add(const coverage_record_key &key,
                     const std::map<std::string, std::uint64_t> &counters) {
  const file_at at{key.line, key.column};
  if (key.kind == "branch") {
    std::vector<std::uint64_t> &a = arms[at];
    for (const auto &[name, n] : counters) {
      char *end = nullptr;
      const unsigned long arm = std::strtoul(name.c_str(), &end, 10);
      if (name.empty() || *end != '\0' || arm > 255)
        continue; // not an arm's counter
      if (a.size() <= arm)
        a.resize(arm + 1, 0);
      a[arm] += n;
    }
  } else if (key.kind == "function") {
    const auto it = counters.find("calls");
    calls[at] += it == counters.end() ? 0 : it->second;
  } else if (key.kind == "code" || key.kind == "macro_template") {
    const auto it = counters.find("hits");
    forms[at] += it == counters.end() ? 0 : it->second;
  }
}

dsl_lcov dsl_report(const dsl_model &model, const dsl_counts &counts) {
  dsl_lcov out;
  const auto get = [](const auto &m, const file_at &at) -> std::uint64_t {
    const auto it = m.find(at);
    return it == m.end() ? 0 : it->second;
  };

  // Lines: each form's, the model's and any the shards counted.
  std::set<file_at> forms = model.forms;
  for (const auto &[at, n] : counts.forms)
    forms.insert(at);
  for (const file_at &at : forms) {
    std::uint64_t &line = out.lines[at.first];
    line = std::max(line, get(counts.forms, at));
  }

  // Branches: each decision's arms, as many as it has (or as the shards counted, if more).
  std::map<file_at, std::uint32_t> decisions = model.decisions;
  for (const auto &[at, arms] : counts.arms) {
    std::uint32_t &n = decisions[at];
    n = std::max(n, static_cast<std::uint32_t>(arms.size()));
  }
  for (const auto &[at, n] : decisions) {
    dsl_lcov::branch b;
    b.line = at.first;
    b.arms.assign(n, 0);
    if (const auto it = counts.arms.find(at); it != counts.arms.end())
      for (std::size_t i = 0; i < it->second.size() && i < n; ++i)
        b.arms[i] = it->second[i];
    b.reached = get(counts.forms, at) > 0 ||
                std::any_of(b.arms.begin(), b.arms.end(), [](std::uint64_t a) { return a > 0; });
    out.branches.push_back(std::move(b));
  }

  // Functions: by name, unique in the file.
  std::map<file_at, std::string> functions = model.functions;
  for (const auto &[at, n] : counts.calls)
    functions.emplace(at, "function");
  std::map<std::string, int> uses;
  for (const auto &[at, name] : functions)
    ++uses[name];
  for (const auto &[at, name] : functions) {
    dsl_lcov::function f;
    f.line = at.first;
    f.name = uses[name] > 1
                 ? name + '@' + std::to_string(at.first) + ':' + std::to_string(at.second)
                 : name;
    f.calls = get(counts.calls, at);
    out.functions.push_back(std::move(f));
  }
  return out;
}

coverage_file dsl_shard(const coverage_registry &registry, const std::string &host) {
  coverage_file f;
  f.host = host;
  f.pid = current_pid();
  f.version = CVC_VERSION_STRING;
  f.unmapped = registry.unmapped();
  f.anonymous = registry.anonymous_hits();
  registry.collect(f);
  return f;
}

} // namespace cvc::state_exec

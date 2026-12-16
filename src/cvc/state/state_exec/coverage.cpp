// coverage.cpp — DSL coverage: origins, the registry and its merge (coverage.h).

#include "form_class.h"

#include <algorithm>
#include <cvc/state/state_exec/coverage.h>
#include <utility>

namespace cvc::state_exec {

// -- Shards -----------------------------------------------------------------------------------

void coverage_shard::call(const closure &cls) {
  const auto *first = cls.body.empty() ? nullptr : std::get_if<list_ptr>(&cls.body[0].v);
  if (first && *first)
    function(first->get());
  else
    function_form(cls.body_expr.get());
}

// -- Origins ----------------------------------------------------------------------------------

file_position map_to_file(const source_origin &origin, std::uint32_t text_line,
                          std::uint32_t text_column) {
  if (text_line == 0 || text_column == 0)
    return {};
  const std::uint32_t line = origin.line + (text_line - 1);
  switch (origin.style) {
  case source_style::literal:
  case source_style::folded:
    // A block's lines are the file's, each with the block's indentation (the column of its first
    // character) taken off.
    return {line, origin.column + (text_column - 1)};
  case source_style::none:
  case source_style::plain:
  case source_style::single_quoted:
  case source_style::double_quoted:
    break;
  }
  // The text's first line starts where the text does; a later line starts at the file line's start
  // (exact for a script; for a flow scalar, YAML took the line's indentation off: approximate).
  return {line, text_line == 1 ? origin.column + (text_column - 1) : text_column};
}

const char *to_string(list_kind kind) {
  switch (kind) {
  case list_kind::code:
    return "code";
  case list_kind::syntax:
    return "syntax";
  case list_kind::data:
    return "data";
  case list_kind::macro_template:
    return "macro_template";
  }
  return "?";
}

const char *to_string(decision_kind kind) {
  switch (kind) {
  case decision_kind::none:
    return "none";
  case decision_kind::if_:
    return "if";
  case decision_kind::and_:
    return "and";
  case decision_kind::or_:
    return "or";
  case decision_kind::while_:
    return "while";
  case decision_kind::for_:
    return "for";
  case decision_kind::try_:
    return "try";
  case decision_kind::with_lock:
    return "with-lock";
  }
  return "?";
}

// -- The registry -----------------------------------------------------------------------------

struct coverage_registry::program_rec {
  struct list_rec {
    std::uint32_t parent = npos;
    std::uint32_t line = 0;
    std::uint32_t column = 0;
    std::uint32_t arm_base = npos; // a decision's first arm in arm_hits
    list_class cls;
  };
  std::vector<value_t> forms;  // the program's top-level forms
  std::vector<list_ptr> keep;  // every list in it, so that none is freed (and its address reused)
  std::vector<list_rec> lists; // by index (pre-order)
  std::vector<function_info> functions;
  std::unordered_map<std::uint32_t, std::uint32_t> function_by_body; // list index -> function
  std::unordered_map<std::uint32_t, std::uint32_t> function_by_form;
  std::vector<origin_id> origins; // empty: <anonymous>
  bool shared = false;
  std::vector<std::uint64_t> form_hits; // by list index
  std::vector<std::uint64_t> arm_hits;  // by list_rec::arm_base + arm
  std::vector<std::uint64_t> function_hits;
};

namespace {
// The key add_origin() finds an equal origin by.
std::string origin_text(const source_origin &o) {
  std::string k = o.file;
  k += '\0';
  k += std::to_string(o.line);
  k += ':';
  k += std::to_string(o.column);
  k += ':';
  k += std::to_string(static_cast<int>(o.style));
  k += '\0';
  k += o.key_path;
  return k;
}
} // namespace

coverage_registry::coverage_registry() = default;
coverage_registry::~coverage_registry() = default;

coverage_registry::origin_id coverage_registry::add_origin(const source_origin &origin) {
  std::lock_guard<std::mutex> lock(_mutex);
  auto [it, added] = _origin_ids.try_emplace(origin_text(origin), 0);
  if (added) {
    _origins.push_back(origin);
    it->second = static_cast<origin_id>(_origins.size());
  }
  return it->second;
}

source_origin coverage_registry::origin(origin_id id) const {
  std::lock_guard<std::mutex> lock(_mutex);
  if (id == 0 || id > _origins.size())
    return {};
  return _origins[id - 1];
}

void coverage_registry::add_text(std::string_view text, origin_id origin) {
  std::lock_guard<std::mutex> lock(_mutex);
  if (origin == 0 || origin > _origins.size())
    return;
  std::vector<origin_id> &ids = _texts[std::string(text)];
  if (std::find(ids.begin(), ids.end(), origin) == ids.end())
    ids.push_back(origin);
}

std::vector<coverage_registry::origin_id>
coverage_registry::origins_of_text(std::string_view text) const {
  std::lock_guard<std::mutex> lock(_mutex);
  const auto it = _texts.find(std::string(text));
  return it == _texts.end() ? std::vector<origin_id>{} : it->second;
}

std::size_t coverage_registry::register_program(std::vector<value_t> forms, std::string_view text,
                                                std::vector<list_span> spans, origin_id origin) {
  // Classify outside the lock: it touches only `forms`.
  detail::classified_program classified = detail::classify_program(forms);
  std::unordered_map<const void *, std::pair<std::uint32_t, std::uint32_t>> starts;
  starts.reserve(spans.size());
  for (const list_span &s : spans)
    starts.try_emplace(s.list, s.line, s.column);

  auto rec = std::make_unique<program_rec>();
  rec->keep.reserve(classified.lists.size());
  rec->lists.reserve(classified.lists.size());
  std::uint32_t arms = 0;
  for (const detail::classified_list &cl : classified.lists) {
    program_rec::list_rec r;
    r.parent = cl.parent;
    r.cls = cl.cls;
    if (const auto it = starts.find(cl.list.get()); it != starts.end()) {
      r.line = it->second.first;
      r.column = it->second.second;
    }
    if (cl.cls.arms > 0) {
      r.arm_base = arms;
      arms += cl.cls.arms;
    }
    rec->lists.push_back(r);
    rec->keep.push_back(cl.list);
  }
  rec->form_hits.assign(rec->lists.size(), 0);
  rec->arm_hits.assign(arms, 0);
  for (detail::classified_function &f : classified.functions) {
    const auto i = static_cast<std::uint32_t>(rec->functions.size());
    if (f.body != npos)
      rec->function_by_body.try_emplace(f.body, i);
    if (f.form != npos)
      rec->function_by_form.try_emplace(f.form, i);
    rec->functions.push_back({std::move(f.name), f.form, f.body});
  }
  rec->function_hits.assign(rec->functions.size(), 0);
  rec->forms = std::move(forms);

  std::lock_guard<std::mutex> lock(_mutex);
  if (origin != 0 && origin <= _origins.size()) {
    rec->origins.push_back(origin);
  } else if (const auto it = _texts.find(std::string(text)); it != _texts.end()) {
    rec->origins = it->second;
  }
  rec->shared = rec->origins.size() > 1;
  const auto program = static_cast<std::uint32_t>(_programs.size());
  for (std::uint32_t i = 0; i < rec->keep.size(); ++i)
    _by_address.try_emplace(rec->keep[i].get(), location{program, i}); // the first one stays
  _programs.push_back(std::move(rec));
  return program;
}

const coverage_registry::location *coverage_registry::locate(const void *list) const {
  const auto it = _by_address.find(list);
  return it == _by_address.end() ? nullptr : &it->second;
}

coverage_registry::list_info coverage_registry::info_of(const location &at) const {
  const program_rec::list_rec &r = _programs[at.program]->lists[at.list];
  return {at.program, at.list, r.parent, r.line, r.column, r.cls};
}

std::optional<coverage_registry::list_info> coverage_registry::find(const void *list) const {
  std::lock_guard<std::mutex> lock(_mutex);
  const location *at = locate(list);
  if (!at)
    return std::nullopt;
  return info_of(*at);
}

std::vector<coverage_registry::list_info> coverage_registry::lists(std::size_t program) const {
  std::lock_guard<std::mutex> lock(_mutex);
  std::vector<list_info> out;
  if (program >= _programs.size())
    return out;
  const auto n = static_cast<std::uint32_t>(_programs[program]->lists.size());
  out.reserve(n);
  for (std::uint32_t i = 0; i < n; ++i)
    out.push_back(info_of({static_cast<std::uint32_t>(program), i}));
  return out;
}

std::vector<coverage_registry::function_info>
coverage_registry::functions(std::size_t program) const {
  std::lock_guard<std::mutex> lock(_mutex);
  return program < _programs.size() ? _programs[program]->functions : std::vector<function_info>{};
}

std::size_t coverage_registry::programs() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _programs.size();
}

coverage_registry::program_info coverage_registry::program(std::size_t program) const {
  std::lock_guard<std::mutex> lock(_mutex);
  if (program >= _programs.size())
    return {};
  const program_rec &p = *_programs[program];
  return {p.origins, p.shared, p.lists.size(), p.functions.size()};
}

std::vector<coverage_key> coverage_registry::keys_of(const void *list) const {
  std::lock_guard<std::mutex> lock(_mutex);
  std::vector<coverage_key> out;
  const location *at = locate(list);
  if (!at)
    return out;
  const program_rec &p = *_programs[at->program];
  const program_rec::list_rec &r = p.lists[at->list];
  for (origin_id id : p.origins) {
    const source_origin &o = _origins[id - 1];
    const file_position pos = map_to_file(o, r.line, r.column);
    out.push_back({o.file, pos.line, pos.column, r.cls.kind, p.shared});
  }
  return out;
}

void coverage_registry::count_form(const location &at, std::uint64_t n) {
  program_rec &p = *_programs[at.program];
  p.form_hits[at.list] += n;
  if (p.origins.empty())
    _anonymous_hits += n;
}

void coverage_registry::merge(coverage_shard &shard) {
  std::lock_guard<std::mutex> lock(_mutex);
  shard.forms().for_each([&](const void *list, std::uint64_t n) {
    if (const location *at = locate(list))
      count_form(*at, n);
    else
      _unmapped += n;
  });
  shard.evaluator_forms().for_each([&](const void *list, std::uint64_t n) {
    if (const location *at = locate(list))
      count_form(*at, n); // a program's own (begin ...)
    else
      _evaluator_hits += n;
  });
  shard.templates().for_each([&](const void *list, std::uint64_t n) {
    // Only a registered macro template counts: the (begin ...) defmacro made of several, and the
    // lists inside a one-form template (data), are passed over.
    if (const location *at = locate(list);
        at && _programs[at->program]->lists[at->list].cls.kind == list_kind::macro_template)
      count_form(*at, n);
  });
  shard.arms().for_each([&](const detail::tagged_address &k, std::uint64_t n) {
    const location *at = locate(k.list);
    if (!at) {
      _unmapped += n;
      return;
    }
    program_rec &p = *_programs[at->program];
    const program_rec::list_rec &r = p.lists[at->list];
    if (r.arm_base == npos || k.n >= r.cls.arms) {
      _unmapped += n;
      return;
    }
    p.arm_hits[r.arm_base + k.n] += n;
  });
  shard.functions().for_each([&](const detail::tagged_address &k, std::uint64_t n) {
    // k.n: 0 names the function by its first body form, 1 by its defining list.
    const location *at = locate(k.list);
    if (at) {
      program_rec &p = *_programs[at->program];
      const auto &by = k.n == 0 ? p.function_by_body : p.function_by_form;
      if (const auto it = by.find(at->list); it != by.end()) {
        p.function_hits[it->second] += n;
        return;
      }
    }
    _unmapped += n;
  });
  shard.clear();
}

std::uint64_t coverage_registry::form_hits(const void *list) const {
  std::lock_guard<std::mutex> lock(_mutex);
  const location *at = locate(list);
  return at ? _programs[at->program]->form_hits[at->list] : 0;
}

std::uint64_t coverage_registry::arm_hits(const void *form, std::uint32_t arm) const {
  std::lock_guard<std::mutex> lock(_mutex);
  const location *at = locate(form);
  if (!at)
    return 0;
  const program_rec &p = *_programs[at->program];
  const program_rec::list_rec &r = p.lists[at->list];
  return r.arm_base == npos || arm >= r.cls.arms ? 0 : p.arm_hits[r.arm_base + arm];
}

std::uint64_t coverage_registry::function_hits(std::size_t program, std::size_t function) const {
  std::lock_guard<std::mutex> lock(_mutex);
  if (program >= _programs.size() || function >= _programs[program]->function_hits.size())
    return 0;
  return _programs[program]->function_hits[function];
}

std::uint64_t coverage_registry::unmapped() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _unmapped;
}

std::uint64_t coverage_registry::anonymous_hits() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _anonymous_hits;
}

std::uint64_t coverage_registry::evaluator_hits() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _evaluator_hits;
}

coverage_registry::program_counts coverage_registry::counts(std::size_t program) const {
  std::lock_guard<std::mutex> lock(_mutex);
  program_counts out;
  if (program >= _programs.size())
    return out;
  const program_rec &p = *_programs[program];
  out.forms = p.form_hits;
  out.arms.resize(p.lists.size());
  for (std::size_t i = 0; i < p.lists.size(); ++i) {
    const program_rec::list_rec &r = p.lists[i];
    if (r.arm_base != npos)
      out.arms[i].assign(p.arm_hits.begin() + r.arm_base,
                         p.arm_hits.begin() + r.arm_base + r.cls.arms);
  }
  out.functions = p.function_hits;
  return out;
}

void coverage_registry::reset() {
  std::vector<std::unique_ptr<program_rec>> dropped;
  {
    std::lock_guard<std::mutex> lock(_mutex);
    dropped.swap(_programs);
    _by_address.clear();
    _unmapped = 0;
    _anonymous_hits = 0;
    _evaluator_hits = 0;
  }
  // The lists are freed here, outside the lock.
}

} // namespace cvc::state_exec

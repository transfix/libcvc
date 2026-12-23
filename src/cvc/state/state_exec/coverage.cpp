// coverage.cpp — DSL coverage: origins, the registry and its merge (coverage.h).

#include "form_class.h"

#include <algorithm>
#include <cctype>
#include <cvc/state/state_exec/coverage.h>
#include <cvc/state/state_exec/coverage_file.h>
#include <iterator>
#include <map>
#include <utility>

namespace cvc::state_exec {

// -- Shards -----------------------------------------------------------------------------------

void coverage_shard::call(const closure &cls) {
  const auto *first = cls.body.empty() ? nullptr : std::get_if<list_ptr>(&cls.body[0].v);
  if (first && *first)
    function(*first);
  else if (cls.body_expr)
    function_form(cls.body_expr);
  else
    function_form(static_cast<const void *>(nullptr)); // made without coverage: unmapped
}

void coverage_shard::switch_to(std::uint32_t context) {
  // Park the tables in force under their context, in the place of the ones `context` had (empty,
  // the first time), which come into force.
  auto it = std::find_if(_others.begin(), _others.end(),
                         [context](const auto &o) { return o.first == context; });
  if (it == _others.end()) {
    _others.emplace_back(context, tables{});
    it = std::prev(_others.end());
  }
  std::swap(it->second, _now);
  it->first = _now_context;
  _now_context = context;
}

// -- Origins ----------------------------------------------------------------------------------

file_position map_to_file(const source_origin &origin, std::uint32_t text_line,
                          std::uint32_t text_column) {
  if (text_line == 0 || text_column == 0)
    return {};
  if (!origin.remap.empty()) { // where the list is written, in the text it was made from
    const auto at = std::lower_bound(
        origin.remap.begin(), origin.remap.end(), std::pair{text_line, text_column},
        [](const text_remap &r, const auto &p) { return std::pair{r.run_line, r.run_column} < p; });
    if (at == origin.remap.end() || at->run_line != text_line || at->run_column != text_column)
      return {};
    text_line = at->line;
    text_column = at->column;
  }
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
  std::vector<origin_id> origins; // empty: <anonymous>, or credited by segment
  bool shared = false;
  // With no origins of its own: a run of sibling lists, and every list in them, whose text was
  // recorded (add_text), credited to that text's origins. By `first`.
  struct segment {
    std::uint32_t first = 0; // its lists' indices, first to last (pre-order: one range)
    std::uint32_t last = 0;
    std::uint32_t line = 0; // where it starts in the program's text
    std::uint32_t column = 0;
    std::vector<text_origin> origins;
  };
  std::vector<segment> segments;
  std::vector<std::uint64_t> form_hits; // by list index
  std::vector<std::uint64_t> arm_hits;  // by list_rec::arm_base + arm
  std::vector<std::uint64_t> function_hits;
  // ACV-8: the part of those counts made in each context (1, 2, ...) that counted any.
  struct hits {
    std::vector<std::uint64_t> forms, arms, functions;
  };
  std::map<std::uint32_t, hits> contexts;

  // Context `context`'s counts, made the first time.
  hits &in(std::uint32_t context) {
    auto [it, fresh] = contexts.try_emplace(context);
    if (fresh) {
      it->second.forms.assign(form_hits.size(), 0);
      it->second.arms.assign(arm_hits.size(), 0);
      it->second.functions.assign(function_hits.size(), 0);
    }
    return it->second;
  }

  // The segment list `list` is in, or null.
  const segment *segment_of(std::uint32_t list) const {
    const auto it = std::upper_bound(segments.begin(), segments.end(), list,
                                     [](std::uint32_t l, const segment &s) { return l < s.first; });
    if (it == segments.begin())
      return nullptr;
    const segment &s = *std::prev(it);
    return list <= s.last ? &s : nullptr;
  }
  // Whether a hit on list `list` is anonymous: credited to no origin.
  bool anonymous(std::uint32_t list) const { return origins.empty() && !segment_of(list); }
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
  for (const text_remap &r : o.remap) {
    k += '\0';
    k += std::to_string(r.run_line) + ',' + std::to_string(r.run_column) + ',' +
         std::to_string(r.line) + ',' + std::to_string(r.column);
  }
  return k;
}

// Where `text` is once leading whitespace and `;` comments, and trailing whitespace, are left out
// (from, to), and the 1-based line and column (in bytes, as the parser counts) of its start.
struct trimmed_at {
  std::size_t from = 0, to = 0;
  std::uint32_t line = 1, column = 1;
};
trimmed_at trim_text(std::string_view text) {
  trimmed_at t;
  std::size_t bol = 0;
  std::size_t i = 0;
  while (i < text.size()) {
    const char c = text[i];
    if (c == ';') {
      while (i < text.size() && text[i] != '\n')
        ++i;
    } else if (std::isspace(static_cast<unsigned char>(c))) {
      if (c == '\n') {
        ++t.line;
        bol = i + 1;
      }
      ++i;
    } else {
      break;
    }
  }
  std::size_t to = text.size();
  while (to > i && std::isspace(static_cast<unsigned char>(text[to - 1])))
    --to;
  t.from = i;
  t.to = to;
  t.column = static_cast<std::uint32_t>(i - bol + 1);
  return t;
}

// Whether text[from, to) holds only whitespace and `;` comments.
bool blank(std::string_view text, std::size_t from, std::size_t to) {
  for (std::size_t i = from; i < to; ++i) {
    if (text[i] == ';') {
      while (i < to && text[i] != '\n')
        ++i;
    } else if (!std::isspace(static_cast<unsigned char>(text[i]))) {
      return false;
    }
  }
  return true;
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
  // And trimmed, for a program that holds it among other text (find_segments).
  const trimmed_at t = trim_text(text);
  if (t.to <= t.from)
    return;
  auto [it, fresh] = _trimmed.try_emplace(std::string(text.substr(t.from, t.to - t.from)));
  if (fresh) {
    ++_trimmed_sizes[it->first.size()];
    _trimmed_longest = std::max(_trimmed_longest, it->first.size());
  }
  std::vector<text_origin> &at = it->second;
  if (std::none_of(at.begin(), at.end(), [&](const text_origin &o) { return o.id == origin; }))
    at.push_back({origin, t.line, t.column});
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
  std::unordered_map<const void *, const list_span *> span_of;
  span_of.reserve(spans.size());
  for (const list_span &s : spans)
    span_of.try_emplace(s.list, &s);
  std::vector<list_span> by_index(classified.lists.size()); // each list's span, by its index

  auto rec = std::make_unique<program_rec>();
  rec->keep.reserve(classified.lists.size());
  rec->lists.reserve(classified.lists.size());
  std::uint32_t arms = 0;
  for (const detail::classified_list &cl : classified.lists) {
    program_rec::list_rec r;
    r.parent = cl.parent;
    r.cls = cl.cls;
    if (const auto it = span_of.find(cl.list.get()); it != span_of.end()) {
      r.line = it->second->line;
      r.column = it->second->column;
      by_index[rec->lists.size()] = *it->second;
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
  } else if (!_trimmed.empty()) {
    find_segments(*rec, text, by_index);
  }
  rec->shared = rec->origins.size() > 1;
  const auto program = static_cast<std::uint32_t>(_programs.size());
  for (std::uint32_t i = 0; i < rec->keep.size(); ++i)
    _by_address.try_emplace(rec->keep[i].get(), location{program, i}); // the first one stays
  _programs.push_back(std::move(rec));
  return program;
}

void coverage_registry::find_segments(program_rec &p, std::string_view text,
                                      const std::vector<list_span> &spans) const {
  // Each list's lists, in order, and where its own end in the pre-order (its last descendant).
  const auto n = static_cast<std::uint32_t>(p.lists.size());
  std::vector<std::vector<std::uint32_t>> kids(n);
  std::vector<std::uint32_t> top, subtree_end(n);
  for (std::uint32_t i = 0; i < n; ++i) {
    subtree_end[i] = i;
    (p.lists[i].parent == npos ? top : kids[p.lists[i].parent]).push_back(i);
  }
  for (std::uint32_t i = n; i-- > 0;)
    if (const std::uint32_t up = p.lists[i].parent; up != npos)
      subtree_end[up] = std::max(subtree_end[up], subtree_end[i]);
  const auto spanned = [&](std::uint32_t i) {
    return spans[i].end > spans[i].offset && spans[i].end <= text.size();
  };

  // A level's lists, matched from the left: at each, the longest run of it and its next siblings
  // whose text was recorded. At the top any run counts (a host joins texts one after another);
  // inside a code form, only one that runs to the form's end (a host wraps a text in a form of
  // its own, as a resident's loop holds its body), so a form that merely equals a recorded text
  // is not credited to it. A code form no run covers is looked into in turn.
  struct level {
    const std::vector<std::uint32_t> *lists;
    std::uint32_t parent;
  };
  std::vector<level> work{{&top, npos}};
  while (!work.empty()) {
    const level at = work.back();
    work.pop_back();
    const std::vector<std::uint32_t> &c = *at.lists;
    for (std::size_t i = 0; i < c.size();) {
      std::size_t best = c.size();
      const std::vector<text_origin> *origins = nullptr;
      if (spanned(c[i])) {
        const std::size_t from = spans[c[i]].offset;
        for (std::size_t j = i; j < c.size(); ++j) {
          if (!spanned(c[j]))
            continue;
          const std::size_t len = spans[c[j]].end - from;
          if (len > _trimmed_longest)
            break;
          if (at.parent != npos &&
              !blank(text, spans[c[j]].end, spans[at.parent].end - 1)) // the form's `)`
            continue;
          if (!_trimmed_sizes.count(len))
            continue;
          if (const auto it = _trimmed.find(std::string(text.substr(from, len)));
              it != _trimmed.end()) {
            best = j;
            origins = &it->second;
          }
        }
      }
      if (origins) {
        p.segments.push_back(
            {c[i], subtree_end[c[best]], spans[c[i]].line, spans[c[i]].column, *origins});
        i = best + 1;
        continue;
      }
      if (p.lists[c[i]].cls.kind == list_kind::code && spanned(c[i]) && !kids[c[i]].empty())
        work.push_back({&kids[c[i]], c[i]});
      ++i;
    }
  }
  std::sort(p.segments.begin(), p.segments.end(),
            [](const program_rec::segment &a, const program_rec::segment &b) {
              return a.first < b.first;
            });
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
  return {p.origins, p.shared, p.lists.size(), p.functions.size(), p.segments.size()};
}

void coverage_registry::keys_locked(const program_rec &p, std::uint32_t list,
                                    std::vector<coverage_key> &out) const {
  const program_rec::list_rec &r = p.lists[list];
  for (origin_id id : p.origins) {
    const source_origin &o = _origins[id - 1];
    const file_position pos = map_to_file(o, r.line, r.column);
    out.push_back({o.file, pos.line, pos.column, r.cls.kind, p.shared});
  }
  if (!p.origins.empty())
    return;
  const program_rec::segment *s = p.segment_of(list);
  if (!s || r.line < s->line)
    return;
  // Its place in the run, then in the text the run was recorded as (whose later lines are the
  // run's), then in that text's file.
  const std::uint32_t rel_line = r.line - s->line + 1;
  const std::uint32_t rel_column = rel_line == 1 ? r.column - s->column + 1 : r.column;
  for (const text_origin &t : s->origins) {
    const source_origin &o = _origins[t.id - 1];
    const file_position pos = map_to_file(o, t.line + rel_line - 1,
                                          rel_line == 1 ? t.column + rel_column - 1 : rel_column);
    out.push_back({o.file, pos.line, pos.column, r.cls.kind, s->origins.size() > 1});
  }
}

std::vector<coverage_key> coverage_registry::keys_of(const void *list) const {
  std::lock_guard<std::mutex> lock(_mutex);
  std::vector<coverage_key> out;
  if (const location *at = locate(list))
    keys_locked(*_programs[at->program], at->list, out);
  return out;
}

std::vector<coverage_key> coverage_registry::keys_of(std::size_t program,
                                                     std::uint32_t list) const {
  std::lock_guard<std::mutex> lock(_mutex);
  std::vector<coverage_key> out;
  if (program < _programs.size() && list < _programs[program]->lists.size())
    keys_locked(*_programs[program], list, out);
  return out;
}

void coverage_registry::count_form(const location &at, std::uint64_t n, std::uint32_t context) {
  program_rec &p = *_programs[at.program];
  p.form_hits[at.list] += n;
  if (context != 0)
    p.in(context).forms[at.list] += n;
  if (p.anonymous(at.list))
    _anonymous_hits += n;
}

void coverage_registry::merge(coverage_shard &shard) {
  std::lock_guard<std::mutex> lock(_mutex);
  shard.for_each_context([&](std::uint32_t context, const coverage_shard::tables &t) {
    t.forms.for_each([&](const void *list, std::uint64_t n) {
      if (const location *at = locate(list))
        count_form(*at, n, context);
      else
        _unmapped += n;
    });
    t.evaluator_forms.for_each([&](const void *list, std::uint64_t n) {
      if (const location *at = locate(list))
        count_form(*at, n, context); // a program's own (begin ...)
      else
        _evaluator_hits += n;
    });
    t.templates.for_each([&](const void *list, std::uint64_t n) {
      // Only a registered macro template counts: the (begin ...) defmacro made of several, and
      // the lists inside a one-form template (data), are passed over.
      if (const location *at = locate(list);
          at && _programs[at->program]->lists[at->list].cls.kind == list_kind::macro_template)
        count_form(*at, n, context);
    });
    t.arms.for_each([&](const detail::tagged_address &k, std::uint64_t n) {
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
      if (context != 0)
        p.in(context).arms[r.arm_base + k.n] += n;
    });
    t.functions.for_each([&](const detail::tagged_address &k, std::uint64_t n) {
      // k.n: 0 names the function by its first body form, 1 by its defining list.
      const location *at = locate(k.list);
      if (at) {
        program_rec &p = *_programs[at->program];
        const auto &by = k.n == 0 ? p.function_by_body : p.function_by_form;
        if (const auto it = by.find(at->list); it != by.end()) {
          p.function_hits[it->second] += n;
          if (context != 0)
            p.in(context).functions[it->second] += n;
          return;
        }
      }
      _unmapped += n;
    });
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

void coverage_registry::collect(coverage_file &out) const {
  using records = std::map<coverage_record_key, std::map<std::string, std::uint64_t>>;
  std::vector<coverage_key> keys;
  // A program's counts (its totals, or one context's part of them) as records.
  const auto add_program = [&](records &to, const program_rec &p,
                               const std::vector<std::uint64_t> &forms,
                               const std::vector<std::uint64_t> &arms,
                               const std::vector<std::uint64_t> &functions) {
    const auto add = [&](std::uint32_t list, const char *kind, const std::string &counter,
                         std::uint64_t n) {
      keys.clear();
      keys_locked(p, list, keys);
      for (const coverage_key &k : keys)
        if (k.line != 0)
          to[{k.file, k.line, k.column, kind ? kind : to_string(k.kind), k.shared}][counter] += n;
    };
    for (std::uint32_t i = 0; i < p.lists.size(); ++i) {
      const program_rec::list_rec &r = p.lists[i];
      if (const std::uint64_t n = forms[i];
          n != 0 && (r.cls.kind == list_kind::code || r.cls.kind == list_kind::macro_template))
        add(i, nullptr, "hits", n);
      if (r.arm_base != npos)
        for (std::uint32_t arm = 0; arm < r.cls.arms; ++arm)
          if (const std::uint64_t n = arms[r.arm_base + arm])
            add(i, "branch", std::to_string(arm), n);
    }
    for (std::size_t f = 0; f < p.functions.size(); ++f)
      if (const std::uint64_t n = functions[f]; n != 0 && p.functions[f].form < p.lists.size())
        add(p.functions[f].form, "function", "calls", n);
  };
  const auto put = [](std::vector<coverage_record> &layer, records &from) {
    layer.reserve(layer.size() + from.size());
    for (auto &[k, c] : from)
      layer.push_back({k, std::move(c)});
  };

  std::vector<coverage_record> &layer = out.layers["dsl"]; // measured, whatever ran
  records total;
  std::map<std::uint32_t, records> by_context;
  std::lock_guard<std::mutex> lock(_mutex);
  for (const auto &rec : _programs) {
    const program_rec &p = *rec;
    add_program(total, p, p.form_hits, p.arm_hits, p.function_hits);
    for (const auto &[context, h] : p.contexts)
      add_program(by_context[context], p, h.forms, h.arms, h.functions);
  }
  put(layer, total);
  for (auto &[context, r] : by_context) {
    if (r.empty() || context == 0 || context > _contexts.size())
      continue;
    const context_info &c = _contexts[context - 1];
    put(out.tests[{c.file, c.name}]["dsl"], r);
  }
}

std::uint32_t coverage_registry::add_context(const std::string &file, const std::string &name) {
  std::lock_guard<std::mutex> lock(_mutex);
  const context_info c{file, name};
  for (std::size_t i = 0; i < _contexts.size(); ++i)
    if (_contexts[i] == c)
      return static_cast<std::uint32_t>(i + 1);
  _contexts.push_back(c);
  return static_cast<std::uint32_t>(_contexts.size());
}

coverage_registry::context_info coverage_registry::context_of(std::uint32_t id) const {
  std::lock_guard<std::mutex> lock(_mutex);
  return id != 0 && id <= _contexts.size() ? _contexts[id - 1] : context_info{};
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

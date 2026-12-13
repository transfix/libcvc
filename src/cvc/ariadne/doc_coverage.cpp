// Ariadne document coverage, parse layer (doc_coverage.h): the document table, who owns it, the
// parse layer as lcov, and the code-base list. The static walk (census_file) is in loader.cpp,
// beside the loader whose rules it runs.

#include <algorithm>
#include <atomic>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/core/app.h>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>

namespace cvc::ariadne {

namespace se = cvc::state_exec;

const char *to_string(doc_element_kind kind) {
  switch (kind) {
  case doc_element_kind::block:
    return "block";
  case doc_element_kind::widget:
    return "widget";
  case doc_element_kind::include:
    return "include";
  case doc_element_kind::load:
    return "load";
  case doc_element_kind::mount:
    return "mount";
  case doc_element_kind::scene_node:
    return "scene_node";
  case doc_element_kind::use:
    return "use";
  case doc_element_kind::data:
    return "data";
  case doc_element_kind::import:
    return "import";
  case doc_element_kind::function:
    return "function";
  }
  return "?";
}

// -- The document table -----------------------------------------------------------------------

doc_coverage::doc_coverage(se::coverage_registry *dsl) : _dsl(dsl) {}
doc_coverage::~doc_coverage() = default;

std::string doc_coverage::normal_file(std::string_view file) {
  if (file.empty())
    return std::string();
  return std::filesystem::path(std::string(file)).lexically_normal().generic_string();
}

std::uint32_t doc_coverage::parsed(std::string_view file, std::uint32_t line, std::uint32_t column,
                                   doc_element_kind kind) {
  if (file.empty())
    return 0;
  std::string f = normal_file(file);
  std::lock_guard<std::mutex> lock(_mutex);
  key k{f, line, column, static_cast<std::uint8_t>(kind)};
  const auto it = _by_key.find(k);
  if (it != _by_key.end()) {
    ++_elements[it->second - 1].parsed;
    return it->second;
  }
  doc_element e;
  e.file = std::move(f);
  e.line = line;
  e.column = column;
  e.kind = kind;
  e.parsed = 1;
  _elements.push_back(std::move(e));
  const auto origin = static_cast<std::uint32_t>(_elements.size());
  _by_key.emplace(std::move(k), origin);
  return origin;
}

const std::string *doc_coverage::file_text(const std::string &file) {
  auto it = _files.find(file);
  if (it == _files.end()) {
    std::string text;
    std::ifstream in(std::filesystem::path(file), std::ios::binary);
    if (in)
      text.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    std::vector<std::size_t> starts{0};
    for (std::size_t i = 0; i < text.size(); ++i)
      if (text[i] == '\n')
        starts.push_back(i + 1);
    _lines.emplace(file, std::move(starts));
    it = _files.emplace(file, std::move(text)).first;
  }
  return it->second.empty() ? nullptr : &it->second;
}

// A scalar's node is at its indicator (`|`, `>`), its opening quote, or its first character: the
// text starts on the next line, at the block's indentation; after the quote; or there.
se::source_origin doc_coverage::origin_locked(const std::string &file, std::uint32_t line,
                                              std::uint32_t column) {
  se::source_origin o;
  o.file = file;
  o.line = line;
  o.column = column;
  o.style = se::source_style::plain;
  const std::string *text = file_text(file);
  const std::vector<std::size_t> &starts = _lines[file];
  if (!text || line == 0 || column == 0 || line > starts.size())
    return o;
  const std::size_t at = starts[line - 1] + (column - 1);
  if (at >= text->size())
    return o;
  switch ((*text)[at]) {
  case '"':
    o.style = se::source_style::double_quoted;
    o.column = column + 1;
    return o;
  case '\'':
    o.style = se::source_style::single_quoted;
    o.column = column + 1;
    return o;
  case '|':
  case '>': {
    o.style = (*text)[at] == '|' ? se::source_style::literal : se::source_style::folded;
    o.line = line + 1;
    o.column = 1;
    // The block's indentation: its first line that is not blank.
    for (std::size_t l = line; l < starts.size(); ++l) {
      std::size_t i = starts[l];
      while (i < text->size() && (*text)[i] == ' ')
        ++i;
      if (i < text->size() && (*text)[i] != '\n' && (*text)[i] != '\r') {
        o.column = static_cast<std::uint32_t>(i - starts[l]) + 1;
        break;
      }
    }
    return o;
  }
  default:
    return o;
  }
}

se::source_origin doc_coverage::scalar_origin(std::string_view file, std::uint32_t line,
                                              std::uint32_t column) {
  const std::string f = normal_file(file);
  std::lock_guard<std::mutex> lock(_mutex);
  return origin_locked(f, line, column);
}

void doc_coverage::dsl_scalar(std::string_view file, std::uint32_t line, std::uint32_t column,
                              std::string_view text) {
  if (file.empty())
    return;
  std::string f = normal_file(file);
  std::lock_guard<std::mutex> lock(_mutex);
  key k{f, line, column, 0};
  auto it = _scalar_by_key.find(k);
  if (it == _scalar_by_key.end()) {
    doc_scalar s;
    s.origin = origin_locked(f, line, column);
    s.file = std::move(f);
    s.line = line;
    s.column = column;
    _scalars.push_back(std::move(s));
    it = _scalar_by_key.emplace(std::move(k), _scalars.size() - 1).first;
  }
  doc_scalar &s = _scalars[it->second];
  ++s.parsed;
  s.text.assign(text);
  if (_dsl)
    _dsl->add_text(text, _dsl->add_origin(s.origin));
}

std::uint32_t doc_coverage::function_form(std::string_view file, std::uint32_t line,
                                          std::uint32_t column, std::string_view scalar,
                                          std::size_t offset, std::string_view form) {
  if (file.empty() || offset > scalar.size())
    return 0;
  se::source_origin o;
  {
    const std::string f = normal_file(file);
    std::lock_guard<std::mutex> lock(_mutex);
    o = origin_locked(f, line, column);
  }
  // The form's first character, in the scalar's text and then in the file.
  const std::string_view before = scalar.substr(0, offset);
  const auto text_line = static_cast<std::uint32_t>(std::count(before.begin(), before.end(), '\n'));
  const std::size_t nl = before.rfind('\n');
  const auto text_column =
      static_cast<std::uint32_t>(nl == std::string_view::npos ? offset : offset - nl - 1);
  const se::file_position at = se::map_to_file(o, text_line + 1, text_column + 1);
  const std::uint32_t origin = parsed(o.file, at.line, at.column, doc_element_kind::function);
  if (_dsl) {
    se::source_origin fo = o;
    fo.line = at.line;
    fo.column = at.column;
    _dsl->add_text(form, _dsl->add_origin(fo));
  }
  return origin;
}

doc_element doc_coverage::element(std::uint32_t origin) const {
  std::lock_guard<std::mutex> lock(_mutex);
  if (origin == 0 || origin > _elements.size())
    return {};
  return _elements[origin - 1];
}

std::vector<doc_element> doc_coverage::elements() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _elements;
}

std::vector<doc_scalar> doc_coverage::scalars() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _scalars;
}

std::size_t doc_coverage::size() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _elements.size();
}

std::uint64_t doc_coverage::count(std::string_view file, std::uint32_t line, std::uint32_t column,
                                  doc_element_kind kind) const {
  const key k{normal_file(file), line, column, static_cast<std::uint8_t>(kind)};
  std::lock_guard<std::mutex> lock(_mutex);
  const auto it = _by_key.find(k);
  return it == _by_key.end() ? 0 : _elements[it->second - 1].parsed;
}

// -- Who owns it ------------------------------------------------------------------------------

namespace {
// The app's own (app::slot): made at the first enable_exec_coverage, kept until the app goes.
struct coverage_slot {
  static constexpr const char *app_slot = "cvc.ariadne.exec-coverage";
  std::mutex m;
  std::unique_ptr<coverage_tables> tables;
  std::atomic<coverage_tables *> on{nullptr};
};
} // namespace

coverage_tables *exec_coverage(cvc::app &app) {
  return app.slot<coverage_slot>().on.load(std::memory_order_acquire);
}

coverage_tables &enable_exec_coverage(cvc::app &app) {
  coverage_slot &s = app.slot<coverage_slot>();
  std::lock_guard<std::mutex> lock(s.m);
  if (!s.tables) {
    s.tables = std::make_unique<coverage_tables>();
    s.on.store(s.tables.get(), std::memory_order_release);
  }
  return *s.tables;
}

// -- lcov ---------------------------------------------------------------------------------------

std::string mapped_path(const std::string &file, const lcov_options &options) {
  for (const auto &[from, to] : options.map)
    if (file.compare(0, from.size(), from) == 0)
      return to + file.substr(from.size());
  return file;
}

namespace {
// Each line an element of `census` starts on, with the most any of them was read.
std::map<std::uint32_t, std::uint64_t>
line_counts(const doc_census &census,
            const std::function<std::uint64_t(const doc_element &)> &parsed) {
  std::map<std::uint32_t, std::uint64_t> lines;
  for (const doc_element &e : census.elements) {
    std::uint64_t &n = lines[e.line];
    n = std::max(n, parsed ? parsed(e) : e.parsed);
  }
  return lines;
}
} // namespace

parse_summary summarize(const doc_census &census,
                        const std::function<std::uint64_t(const doc_element &)> &parsed) {
  parse_summary s;
  for (const doc_element &e : census.elements) {
    ++s.elements_found;
    if ((parsed ? parsed(e) : e.parsed) > 0)
      ++s.elements_hit;
  }
  for (const auto &[line, n] : line_counts(census, parsed)) {
    ++s.lines_found;
    if (n > 0)
      ++s.lines_hit;
  }
  return s;
}

std::string write_parse_lcov(const std::vector<doc_census> &files,
                             const std::function<std::uint64_t(const doc_element &)> &parsed,
                             const lcov_options &options) {
  std::ostringstream out;
  for (const doc_census &c : files) {
    if (!c.error.empty())
      continue;
    out << "TN:" << options.test_name << '\n';
    out << "SF:" << mapped_path(c.file, options) << '\n';
    std::size_t found = 0, hit = 0;
    for (const auto &[line, n] : line_counts(c, parsed)) {
      out << "DA:" << line << ',' << n << '\n';
      ++found;
      hit += n > 0 ? 1 : 0;
    }
    out << "LF:" << found << '\n' << "LH:" << hit << '\n' << "end_of_record\n";
  }
  return out.str();
}

// -- The code base ------------------------------------------------------------------------------

namespace {
std::vector<std::string_view> segments(std::string_view path) {
  std::vector<std::string_view> out;
  std::size_t at = 0;
  while (at <= path.size()) {
    const std::size_t slash = path.find('/', at);
    const std::size_t end = slash == std::string_view::npos ? path.size() : slash;
    if (end > at)
      out.push_back(path.substr(at, end - at));
    if (slash == std::string_view::npos)
      break;
    at = slash + 1;
  }
  return out;
}

// `*` and `?` within one name.
bool name_match(std::string_view pat, std::string_view name) {
  std::size_t p = 0, n = 0, star = std::string_view::npos, back = 0;
  while (n < name.size()) {
    if (p < pat.size() && (pat[p] == '?' || pat[p] == name[n])) {
      ++p;
      ++n;
    } else if (p < pat.size() && pat[p] == '*') {
      star = p++;
      back = n;
    } else if (star != std::string_view::npos) {
      p = star + 1;
      n = ++back;
    } else {
      return false;
    }
  }
  while (p < pat.size() && pat[p] == '*')
    ++p;
  return p == pat.size();
}

bool match_from(const std::vector<std::string_view> &g, std::size_t i,
                const std::vector<std::string_view> &p, std::size_t j) {
  while (i < g.size()) {
    if (g[i] == "**") {
      for (std::size_t k = j; k <= p.size(); ++k)
        if (match_from(g, i + 1, p, k))
          return true;
      return false;
    }
    if (j == p.size() || !name_match(g[i], p[j]))
      return false;
    ++i;
    ++j;
  }
  return j == p.size();
}

// Whether something under the directory `dir` could match `glob`.
bool could_hold(const std::vector<std::string_view> &g, const std::vector<std::string_view> &d) {
  for (std::size_t i = 0; i < d.size(); ++i) {
    if (i >= g.size())
      return false;
    if (g[i] == "**")
      return true;
    if (!name_match(g[i], d[i]))
      return false;
  }
  return true;
}
} // namespace

bool glob_match(std::string_view glob, std::string_view path) {
  return match_from(segments(glob), 0, segments(path), 0);
}

bool parse_code_base(std::string_view text, code_base &out, std::string *error) {
  out = code_base{};
  std::size_t number = 0;
  std::istringstream in{std::string(text)};
  for (std::string line; std::getline(in, line);) {
    ++number;
    if (const std::size_t hash = line.find('#'); hash != std::string::npos)
      line.erase(hash);
    std::istringstream words(line);
    std::vector<std::string> w;
    for (std::string s; words >> s;)
      w.push_back(s);
    if (w.empty())
      continue;
    const auto fail = [&](const std::string &why) {
      if (error)
        *error = "line " + std::to_string(number) + ": " + why;
      return false;
    };
    if (w[0] == "exclude") {
      if (w.size() != 2)
        return fail("exclude takes one glob");
      out.exclude.push_back(w[1]);
    } else if (w[0] == "gate" || w[0] == "report") {
      if (w.size() != 3)
        return fail(w[0] + " takes an area and a glob");
      const bool gated = w[0] == "gate";
      auto it = std::find_if(out.areas.begin(), out.areas.end(),
                             [&](const code_base::area &a) { return a.name == w[1]; });
      if (it == out.areas.end()) {
        out.areas.push_back({w[1], gated, {}});
        it = std::prev(out.areas.end());
      } else if (it->gated != gated) {
        return fail("area '" + w[1] + "' is both gated and reported");
      }
      it->globs.push_back(w[2]);
    } else {
      return fail("a rule is gate, report or exclude, not '" + w[0] + "'");
    }
  }
  return true;
}

int code_base_area(const code_base &cb, std::string_view relative) {
  for (const std::string &x : cb.exclude)
    if (glob_match(x, relative))
      return -1;
  for (std::size_t i = 0; i < cb.areas.size(); ++i)
    for (const std::string &g : cb.areas[i].globs)
      if (glob_match(g, relative))
        return static_cast<int>(i);
  return -1;
}

std::vector<std::vector<std::string>> code_base_files(const code_base &cb, const std::string &root,
                                                      const std::string &extension) {
  namespace fs = std::filesystem;
  std::vector<std::vector<std::string>> out(cb.areas.size());
  std::vector<std::vector<std::string_view>> globs;
  for (const code_base::area &a : cb.areas)
    for (const std::string &g : a.globs)
      globs.push_back(segments(g));
  std::error_code ec;
  const fs::path base(root);
  fs::recursive_directory_iterator it(base, fs::directory_options::skip_permission_denied, ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::string rel = fs::relative(it->path(), base, ec).generic_string();
    if (ec)
      break;
    if (it->is_directory(ec)) {
      const std::vector<std::string_view> d = segments(rel);
      if (!std::any_of(globs.begin(), globs.end(),
                       [&](const std::vector<std::string_view> &g) { return could_hold(g, d); }))
        it.disable_recursion_pending();
      continue;
    }
    if (it->path().extension() != extension)
      continue;
    if (const int area = code_base_area(cb, rel); area >= 0)
      out[static_cast<std::size_t>(area)].push_back(rel);
  }
  for (std::vector<std::string> &files : out)
    std::sort(files.begin(), files.end());
  return out;
}

} // namespace cvc::ariadne

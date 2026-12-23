// Ariadne document coverage, parse layer (doc_coverage.h): the document table, who owns it, the
// parse layer as lcov, and the code-base list. The static walk (census_file) is in loader.cpp,
// beside the loader whose rules it runs.

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cvc/ariadne/doc_coverage.h>
#include <cvc/core/app.h>
#include <cvc/core/process.h> // self_path: the shard's host
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/coverage_report.h> // dsl_shard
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
  case doc_element_kind::config:
    return "config";
  }
  return "?";
}

bool realizable(doc_element_kind kind) {
  switch (kind) {
  case doc_element_kind::widget:
  case doc_element_kind::include:
  case doc_element_kind::load:
  case doc_element_kind::mount:
  case doc_element_kind::scene_node:
  case doc_element_kind::use:
  case doc_element_kind::data:
    return true;
  default:
    return false;
  }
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
  _realized.push_back(0);
  _instance.push_back(0);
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
  if (const auto it = _clew.find({file, line, column}); it != _clew.end())
    o.remap = it->second;
  std::size_t at = starts[line - 1] + (column - 1);
  if (at >= text->size())
    return o;
  // A tag (`!clew`) comes before the style's indicator, on the same line.
  if ((*text)[at] == '!') {
    while (at < text->size() && (*text)[at] != ' ' && (*text)[at] != '\n')
      ++at;
    while (at < text->size() && (*text)[at] == ' ')
      ++at;
    if (at >= text->size())
      return o;
    column = static_cast<std::uint32_t>(at - starts[line - 1]) + 1;
    o.column = column;
  }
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

void doc_coverage::written_in_clew(std::string_view file, std::uint32_t line, std::uint32_t column,
                                   std::vector<se::text_remap> remap) {
  if (file.empty())
    return;
  std::lock_guard<std::mutex> lock(_mutex);
  _clew[{normal_file(file), line, column}] = std::move(remap);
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
    if (o.remap.empty()) {
      fo.line = at.line;
      fo.column = at.column;
    } else {
      // Written in clew: the form's text is the scalar's from its start, so its lists' places in
      // it are the scalar's less the form's start; where they are written is unchanged.
      fo.remap.clear();
      const auto last =
          text_line + 1 + static_cast<std::uint32_t>(std::count(form.begin(), form.end(), '\n'));
      for (const se::text_remap &r : o.remap) {
        if (r.run_line < text_line + 1 || r.run_line > last ||
            (r.run_line == text_line + 1 && r.run_column <= text_column))
          continue;
        se::text_remap in = r;
        in.run_line = r.run_line - text_line;
        in.run_column = r.run_line == text_line + 1 ? r.run_column - text_column : r.run_column;
        fo.remap.push_back(in);
      }
    }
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

// -- The runtime layer -------------------------------------------------------------------------

namespace {
// How far realizes() links are followed: a site's instance may be a site too (an include: whose
// unit's root is an include:), never in a cycle, but a bound keeps a bad link from looping.
constexpr int kMaxRealizeChain = 64;
} // namespace

std::uint32_t doc_coverage::context() const { return _dsl ? _dsl->context() : 0; }

void doc_coverage::realized(std::uint32_t origin) {
  if (origin == 0)
    return; // a widget a host made, not the loader: nothing to count it against
  const std::uint32_t c = context();
  std::lock_guard<std::mutex> lock(_mutex);
  for (int i = 0; i < kMaxRealizeChain && origin != 0 && origin <= _realized.size(); ++i) {
    ++_realized[origin - 1];
    if (c != 0)
      ++_contexts[c].realized[origin - 1];
    origin = _instance[origin - 1];
  }
}

void doc_coverage::realizes(std::uint32_t site, std::uint32_t instance) {
  std::lock_guard<std::mutex> lock(_mutex);
  if (site != 0 && site <= _instance.size() && instance != site && instance <= _instance.size())
    _instance[site - 1] = instance;
}

std::uint32_t doc_coverage::instance_of(std::uint32_t site) const {
  std::lock_guard<std::mutex> lock(_mutex);
  return site != 0 && site <= _instance.size() ? _instance[site - 1] : 0;
}

std::uint64_t doc_coverage::realized_count(std::uint32_t origin) const {
  std::lock_guard<std::mutex> lock(_mutex);
  return origin != 0 && origin <= _realized.size() ? _realized[origin - 1] : 0;
}

void doc_coverage::predicate_site(std::uint32_t origin, doc_predicate which, std::string_view file,
                                  std::uint32_t line, std::uint32_t column) {
  if (origin == 0 || file.empty())
    return;
  const std::string f = normal_file(file);
  std::lock_guard<std::mutex> lock(_mutex);
  const se::source_origin o = origin_locked(f, line, column);
  _predicate_sites[{origin, static_cast<std::uint8_t>(which)}] = place{o.file, o.line, o.column};
}

void doc_coverage::predicate(std::uint32_t origin, doc_predicate which, bool value) {
  const std::uint32_t c = context();
  std::lock_guard<std::mutex> lock(_mutex);
  // The widget's own site, else the one of what it realizes (an include: site whose unit has the
  // predicate), as far as the links go.
  for (int i = 0; i < kMaxRealizeChain && origin != 0 && origin <= _instance.size(); ++i) {
    const auto it = _predicate_sites.find({origin, static_cast<std::uint8_t>(which)});
    if (it != _predicate_sites.end()) {
      ++_predicates[it->second][value ? 0 : 1];
      if (c != 0)
        ++_contexts[c].predicates[it->second][value ? 0 : 1];
      return;
    }
    origin = _instance[origin - 1];
  }
  ++_anonymous;
}

std::vector<doc_coverage::predicate_place> doc_coverage::predicate_places() const {
  std::map<place, doc_predicate> at;
  {
    std::lock_guard<std::mutex> lock(_mutex);
    for (const auto &[key, where] : _predicate_sites)
      at.emplace(where, static_cast<doc_predicate>(key.second));
  }
  std::vector<predicate_place> out;
  out.reserve(at.size());
  for (const auto &[where, which] : at)
    out.push_back({std::get<0>(where), std::get<1>(where), std::get<2>(where), which});
  return out;
}

std::vector<std::uint32_t> doc_coverage::program_origins(std::string_view text) const {
  // The program's own text: a host that runs its scope's functions ahead of it counts it by its
  // own (run_init's cov_text), and the DSL registry credits those functions where they are
  // written (coverage_registry::add_text).
  return _dsl ? _dsl->origins_of_text(text) : std::vector<se::coverage_registry::origin_id>{};
}

void doc_coverage::program_event(std::string_view text, int what) {
  const std::vector<se::coverage_registry::origin_id> ids = program_origins(text);
  const std::uint32_t context = this->context();
  const auto count = [what](program_counts &c) {
    switch (what) {
    case -1:
      ++c.runs;
      break;
    case -2:
      ++c.parked;
      break;
    case static_cast<int>(program_end::ok):
      ++c.ok;
      break;
    case static_cast<int>(program_end::raised):
      ++c.raised;
      break;
    default:
      ++c.killed;
      break;
    }
  };
  std::lock_guard<std::mutex> lock(_mutex);
  if (ids.empty()) {
    ++_anonymous;
    return;
  }
  for (const se::coverage_registry::origin_id id : ids) {
    count(_programs[{id, ids.size() > 1}]);
    if (context != 0)
      count(_contexts[context].programs[{id, ids.size() > 1}]);
  }
}

void doc_coverage::program_started(std::string_view text) { program_event(text, -1); }
void doc_coverage::program_parked(std::string_view text) { program_event(text, -2); }
void doc_coverage::program_ended(std::string_view text, program_end how) {
  program_event(text, static_cast<int>(how));
}

std::uint64_t doc_coverage::anonymous() const {
  std::lock_guard<std::mutex> lock(_mutex);
  return _anonymous;
}

// A line per origin: file, line, column, style, key path and remap, tab-separated. The remap is
// a ';' after each list's four numbers, ',' between them (empty: none).
std::string doc_coverage::origins_text(std::string_view text) const {
  std::string out;
  if (!_dsl)
    return out;
  for (const se::coverage_registry::origin_id id : program_origins(text)) {
    const se::source_origin o = _dsl->origin(id);
    out += o.file + '\t' + std::to_string(o.line) + '\t' + std::to_string(o.column) + '\t' +
           std::to_string(static_cast<int>(o.style)) + '\t' + o.key_path + '\t';
    for (const se::text_remap &r : o.remap)
      out += std::to_string(r.run_line) + ',' + std::to_string(r.run_column) + ',' +
             std::to_string(r.line) + ',' + std::to_string(r.column) + ';';
    out += '\n';
  }
  return out;
}

void doc_coverage::add_origins_text(std::string_view text, std::string_view origins) {
  if (!_dsl)
    return;
  while (!origins.empty()) {
    const std::size_t nl = origins.find('\n');
    std::string_view line = origins.substr(0, nl);
    origins = nl == std::string_view::npos ? std::string_view() : origins.substr(nl + 1);
    std::string_view part[6];
    for (std::string_view &f : part) {
      const std::size_t tab = line.find('\t');
      f = line.substr(0, tab);
      line = tab == std::string_view::npos ? std::string_view() : line.substr(tab + 1);
    }
    se::source_origin o;
    o.file.assign(part[0]);
    if (o.file.empty())
      continue;
    o.line = static_cast<std::uint32_t>(std::strtoul(std::string(part[1]).c_str(), nullptr, 10));
    o.column = static_cast<std::uint32_t>(std::strtoul(std::string(part[2]).c_str(), nullptr, 10));
    const int style = std::atoi(std::string(part[3]).c_str());
    o.style = style >= 0 && style <= static_cast<int>(se::source_style::double_quoted)
                  ? static_cast<se::source_style>(style)
                  : se::source_style::none;
    o.key_path.assign(part[4]);
    for (std::string_view rest = part[5]; !rest.empty();) {
      const std::size_t end = rest.find(';');
      std::string entry(rest.substr(0, end));
      rest = end == std::string_view::npos ? std::string_view() : rest.substr(end + 1);
      unsigned long n[4] = {0, 0, 0, 0};
      char *at = entry.data();
      for (unsigned long &v : n) {
        v = std::strtoul(at, &at, 10);
        if (*at == ',')
          ++at;
      }
      o.remap.push_back({static_cast<std::uint32_t>(n[0]), static_cast<std::uint32_t>(n[1]),
                         static_cast<std::uint32_t>(n[2]), static_cast<std::uint32_t>(n[3])});
    }
    _dsl->add_text(text, _dsl->add_origin(o));
  }
}

void doc_coverage::collect(se::coverage_file &out) const {
  std::vector<se::coverage_record> &parse = out.layers["parse"];
  std::vector<se::coverage_record> &runtime = out.layers["runtime"];
  const auto counts = [](std::initializer_list<std::pair<const char *, std::uint64_t>> l) {
    std::map<std::string, std::uint64_t> m;
    for (const auto &[name, n] : l)
      if (n != 0)
        m[name] = n;
    return m;
  };
  // The predicates' and programs' runtime records: the totals', or one context's part of them.
  const auto add_runtime =
      [&](std::vector<se::coverage_record> &to,
          const std::map<place, std::array<std::uint64_t, 2>> &predicates,
          const std::map<std::pair<std::uint32_t, bool>, program_counts> &programs) {
        for (const auto &[at, arms] : predicates)
          to.push_back({{std::get<0>(at), std::get<1>(at), std::get<2>(at), "predicate", false},
                        counts({{"true", arms[0]}, {"false", arms[1]}})});
        for (const auto &[id, c] : programs) {
          const se::source_origin o = _dsl ? _dsl->origin(id.first) : se::source_origin{};
          if (o.file.empty())
            continue;
          to.push_back({{o.file, o.line, o.column, "program", id.second},
                        counts({{"runs", c.runs},
                                {"ok", c.ok},
                                {"raised", c.raised},
                                {"killed", c.killed},
                                {"parked", c.parked}})});
        }
      };
  std::lock_guard<std::mutex> lock(_mutex);
  for (std::size_t i = 0; i < _elements.size(); ++i) {
    const doc_element &e = _elements[i];
    se::coverage_record_key k{e.file, e.line, e.column, to_string(e.kind), false};
    parse.push_back({k, counts({{"parsed", e.parsed}})});
    if (_realized[i] != 0)
      runtime.push_back({std::move(k), counts({{"realized", _realized[i]}})});
  }
  add_runtime(runtime, _predicates, _programs);
  for (const auto &[context, cc] : _contexts) {
    const se::coverage_registry::context_info test =
        _dsl ? _dsl->context_of(context) : se::coverage_registry::context_info{};
    if (test.name.empty() && test.file.empty())
      continue;
    std::vector<se::coverage_record> &to = out.tests[{test.file, test.name}]["runtime"];
    for (const auto &[i, n] : cc.realized) {
      const doc_element &e = _elements[i];
      to.push_back(
          {{e.file, e.line, e.column, to_string(e.kind), false}, counts({{"realized", n}})});
    }
    add_runtime(to, cc.predicates, cc.programs);
  }
}

se::coverage_file coverage_tables::shard() const {
  // The DSL layer (what the schedulers bound to it ran, merged so far), then the document's.
  se::coverage_file f = se::dsl_shard(dsl, host);
  f.anonymous += doc.anonymous();
  doc.collect(f);
  return f;
}

std::string coverage_tables::write_shard(std::string *error) const {
  if (shard_dir.empty())
    return std::string();
  se::coverage_file f = shard();
  return se::write_shard(shard_dir, f, error);
}

// -- Who owns it ------------------------------------------------------------------------------

namespace {
// The app's own (app::slot): made at the first enable_exec_coverage, kept until the app goes, when
// it writes its shard if it has a directory (enable_exec_coverage_from_env): what the app
// counted, once it can count no more.
struct coverage_slot {
  static constexpr const char *app_slot = "cvc.ariadne.exec-coverage";
  std::mutex m;
  std::unique_ptr<coverage_tables> tables;
  std::atomic<coverage_tables *> on{nullptr};
  bool env_read = false;     // enable_exec_coverage_from_env has looked (once per app)
  cvc::app *bound = nullptr; // bind_exec_coverage bound this app's exec scheduler
  coverage_slot() = default;
  coverage_slot(const coverage_slot &) = delete;
  coverage_slot &operator=(const coverage_slot &) = delete;
  // As the app stops (first thing in ~app, its scheduler still whole and no longer pumped): the
  // exec scheduler's counts merged and its shard unbound, since this slot, and the registry with
  // it, goes before the scheduler does. What the shard then says is all it counted.
  void app_stop() {
    std::lock_guard<std::mutex> lock(m);
    if (!bound)
      return;
    if (se::async_scheduler *s = bound->exec_scheduler_probe())
      s->set_coverage(nullptr); // merges first
    bound = nullptr;
  }
  ~coverage_slot() {
    if (!tables || tables->shard_dir.empty())
      return;
    try {
      std::string error;
      if (tables->shard_sink) { // SH17e: a confined process's, to the shell
        if (!tables->shard_sink(se::to_json(tables->shard())))
          std::fprintf(stderr, "ari: coverage: the shard was not sent\n");
      } else if (tables->write_shard(&error).empty() && !error.empty())
        std::fprintf(stderr, "ari: %s\n", error.c_str());
    } catch (const std::exception &e) {
      std::fprintf(stderr, "ari: coverage: the shard was not written: %s\n", e.what());
    } catch (...) {
    }
  }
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

coverage_tables *bind_exec_coverage(cvc::app &app) {
  coverage_slot &s = app.slot<coverage_slot>();
  std::lock_guard<std::mutex> lock(s.m);
  if (!s.tables)
    return nullptr;
  if (!s.bound) {
    app.exec_scheduler().set_coverage(&s.tables->dsl);
    s.bound = &app;
  }
  return s.tables.get();
}

coverage_tables *enable_exec_coverage_from_env(cvc::app &app, std::string_view host) {
#if defined(__EMSCRIPTEN__)
  (void)host;
  return exec_coverage(app); // a browser build never turns coverage on
#else
  coverage_slot &s = app.slot<coverage_slot>();
  std::lock_guard<std::mutex> lock(s.m);
  if (!s.env_read) {
    s.env_read = true;
    const char *dir = std::getenv(se::kCoverageEnv);
    if (dir && *dir) {
      if (!s.tables) {
        s.tables = std::make_unique<coverage_tables>();
        s.on.store(s.tables.get(), std::memory_order_release);
      }
      if (s.tables->shard_dir.empty()) {
        s.tables->shard_dir = dir;
        std::string name(host);
        if (name.empty())
          name = cvc::process::self_path().stem().string();
        s.tables->host = name.empty() ? std::string("cvc") : name;
      }
    }
  }
  return s.on.load(std::memory_order_acquire);
#endif
}

std::string set_coverage_env(const std::string &dir) {
  std::string abs; // empty: off
  if (!dir.empty()) {
    std::error_code ec;
    const std::filesystem::path p = std::filesystem::absolute(dir, ec);
    abs = ec ? dir : p.lexically_normal().string();
  }
#if defined(_WIN32)
  _putenv_s(se::kCoverageEnv, abs.c_str());
#else
  setenv(se::kCoverageEnv, abs.c_str(), 1);
#endif
  return abs;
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

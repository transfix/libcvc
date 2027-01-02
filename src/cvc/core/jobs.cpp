/*
  Copyright 2027 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::jobs, the job layer's core (inc/cvc/core/jobs.h, roadmap §5 row J0): the kinds, the
// in-process executor over cvc::result_job and the sliced scheduler, the published jobs.* keys and
// the store.

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cvc/core/app.h>
#include <cvc/core/jobs.h>
#include <cvc/state/state.h>
#include <cvc/state/state_exec/async_scheduler.h>
#include <cvc/state/state_exec/parser.h>
#include <cvc/state/state_exec/printer.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <thread>
#include <utility>

namespace cvc {

namespace {

namespace se = cvc::state_exec;

std::int64_t now_ms() {
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

// ---- the kinds' registry, in the app (never a static: two apps keep their own) ----

struct kind_registry {
  static constexpr const char *app_slot = "cvc::job_kinds";
  std::mutex mu;
  std::map<std::string, std::shared_ptr<const job_kind>> kinds;
};

// ---- the store's text form ----
//
// One line per field, `name value`, with the value as the printer writes it (a string is quoted,
// so a room called "two words" reads back whole). An unknown field name is skipped, so a store
// written by a later libcvc still loads.

void put_field(std::string &out, const char *name, const se::value_t &v) {
  se::print_options po;
  po.strict = true;
  out += name;
  out += ' ';
  out += se::print_source(v, po);
  out += '\n';
}

std::string record_text(const job_record &r) {
  std::string out;
  put_field(out, "id", se::value_t(r.id));
  put_field(out, "kind", se::value_t(r.kind));
  put_field(out, "owner", se::value_t(r.owner));
  put_field(out, "room", se::value_t(r.room));
  put_field(out, "state", se::value_t(std::string(to_string(r.state))));
  put_field(out, "phase", se::value_t(r.phase));
  put_field(out, "error", se::value_t(r.error));
  put_field(out, "summary", se::value_t(r.summary_text));
  put_field(out, "progress", se::value_t(r.progress));
  put_field(out, "created", se::value_t(r.created_ms));
  put_field(out, "started", se::value_t(r.started_ms));
  put_field(out, "finished", se::value_t(r.finished_ms));
  put_field(out, "pages", se::value_t(static_cast<std::int64_t>(r.pages)));
  put_field(out, "pages_stored", se::value_t(static_cast<std::int64_t>(r.pages_stored)));
  put_field(out, "work_ms", se::value_t(r.work_ms));
  put_field(out, "key", se::value_t(r.idempotency_key));
  return out;
}

const std::string *as_string(const se::value_t &v) { return std::get_if<std::string>(&v.v); }

std::int64_t as_int(const se::value_t &v) {
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
    return *i;
  if (const double *d = std::get_if<double>(&v.v))
    return static_cast<std::int64_t>(*d);
  return 0;
}

double as_double(const se::value_t &v) {
  if (const double *d = std::get_if<double>(&v.v))
    return *d;
  if (const std::int64_t *i = std::get_if<std::int64_t>(&v.v))
    return static_cast<double>(*i);
  return 0.0;
}

// ---- a stored value -----------------------------------------------------------------------
//
// print_source refuses a dict, because the reader has no dict literal to read one back from -- and
// a page of rows is a list of dicts, which is most of what a result is. So a value going to the
// store is first written as a tagged form the reader does read: a list as (list ...) and a dict as
// (dict "key" value ...), each element encoded the same way. store_form undoes it. Everything else
// goes through untouched, and a value print_source still refuses -- a data object, a closure -- is
// what `nothing the store can hold` means.

const char *const kListTag = "list";
const char *const kDictTag = "dict";

se::value_t store_form(const se::value_t &v) {
  if (const se::list_ptr *l = std::get_if<se::list_ptr>(&v.v)) {
    std::vector<se::value_t> out;
    out.reserve((*l ? (*l)->size() : 0) + 1);
    out.push_back(se::value_t(se::symbol{kListTag}));
    if (*l)
      for (const se::value_t &e : **l)
        out.push_back(store_form(e));
    return se::make_list(std::move(out));
  }
  if (const se::dict_ptr *d = std::get_if<se::dict_ptr>(&v.v)) {
    std::vector<se::value_t> out;
    out.reserve((*d ? (*d)->size() * 2 : 0) + 1);
    out.push_back(se::value_t(se::symbol{kDictTag}));
    if (*d)
      for (const auto &kv : **d) {
        out.push_back(se::value_t(kv.first));
        out.push_back(store_form(kv.second));
      }
    return se::make_list(std::move(out));
  }
  return v;
}

// The value a store_form came from. A form that is not one of the two tags is itself.
se::value_t value_from_store_form(const se::value_t &v) {
  const se::list_ptr *l = std::get_if<se::list_ptr>(&v.v);
  if (!l || !*l || (*l)->empty())
    return v;
  const se::symbol *head = std::get_if<se::symbol>(&(**l)[0].v);
  if (!head)
    return v;
  if (head->name == kListTag) {
    std::vector<se::value_t> out;
    out.reserve((*l)->size() - 1);
    for (std::size_t i = 1; i < (*l)->size(); ++i)
      out.push_back(value_from_store_form((**l)[i]));
    return se::make_list(std::move(out));
  }
  if (head->name == kDictTag) {
    std::vector<std::pair<std::string, se::value_t>> entries;
    for (std::size_t i = 1; i + 1 < (*l)->size(); i += 2) {
      const std::string *key = std::get_if<std::string>(&(**l)[i].v);
      if (!key)
        return v; // not one of ours after all
      entries.emplace_back(*key, value_from_store_form((**l)[i + 1]));
    }
    return se::make_dict(std::move(entries));
  }
  return v;
}

// `v` as text the store keeps, or nothing when the reader could not read it back.
std::optional<std::string> value_text(const se::value_t &v) {
  try {
    se::print_options po;
    po.strict = true;
    return se::print_source(store_form(v), po);
  } catch (const std::exception &) {
    return std::nullopt; // a data object, a closure: it stays in this process
  }
}

// The value a line's text holds, or nothing when it does not read.
std::optional<se::value_t> read_value(const std::string &text) {
  try {
    const std::vector<se::value_t> forms = se::parse_all(text);
    if (forms.size() != 1)
      return std::nullopt;
    return forms.front();
  } catch (const std::exception &) {
    return std::nullopt; // a store written by hand, or half a line
  }
}

// A record from record_text(). Nothing when the text holds no id.
std::optional<job_record> read_record(const std::string &text) {
  job_record r;
  std::istringstream in(text);
  std::string line;
  while (std::getline(in, line)) {
    const std::size_t sp = line.find(' ');
    if (sp == std::string::npos)
      continue;
    const std::string name = line.substr(0, sp);
    const std::optional<se::value_t> v = read_value(line.substr(sp + 1));
    if (!v)
      continue;
    if (name == "id") {
      if (const std::string *s = as_string(*v))
        r.id = *s;
    } else if (name == "kind") {
      if (const std::string *s = as_string(*v))
        r.kind = *s;
    } else if (name == "owner") {
      if (const std::string *s = as_string(*v))
        r.owner = *s;
    } else if (name == "room") {
      if (const std::string *s = as_string(*v))
        r.room = *s;
    } else if (name == "state") {
      if (const std::string *s = as_string(*v))
        if (const std::optional<job_state> st = job_state_from_string(*s))
          r.state = *st;
    } else if (name == "phase") {
      if (const std::string *s = as_string(*v))
        r.phase = *s;
    } else if (name == "error") {
      if (const std::string *s = as_string(*v))
        r.error = *s;
    } else if (name == "summary") {
      if (const std::string *s = as_string(*v))
        r.summary_text = *s;
    } else if (name == "progress") {
      r.progress = as_double(*v);
    } else if (name == "created") {
      r.created_ms = as_int(*v);
    } else if (name == "started") {
      r.started_ms = as_int(*v);
    } else if (name == "finished") {
      r.finished_ms = as_int(*v);
    } else if (name == "pages") {
      r.pages = static_cast<std::size_t>(std::max<std::int64_t>(0, as_int(*v)));
    } else if (name == "pages_stored") {
      r.pages_stored = static_cast<std::size_t>(std::max<std::int64_t>(0, as_int(*v)));
    } else if (name == "work_ms") {
      r.work_ms = as_int(*v);
    } else if (name == "key") {
      if (const std::string *s = as_string(*v))
        r.idempotency_key = *s;
    }
  }
  if (r.id.empty())
    return std::nullopt;
  return r;
}

// One frame of the app's scheduler, as an Ariadne Runtime pumps it and as wait_sliced_job does
// inside itself: for a job that is queued behind another and has no task of its own to wait on.
void pump_a_frame(cvc::app &app) {
  se::async_scheduler &sched = app.exec_scheduler();
  sched.drain_ingress();
  sched.wake_awaiting();
  const int stepped = sched.sync_step();
  sched.sync_run(200000, 0.1);
  if (stepped == 0)
    std::this_thread::sleep_for(std::chrono::milliseconds(1)); // e.g. a pool chunk is running
}

// An id as a file name: the ids this service makes are digits and letters, but a record loaded
// from elsewhere is not to name a path of its own.
// The number in "j<n>", or 0 for any other id.
std::uint64_t plain_id_number(const std::string &id) {
  if (id.size() < 2 || id[0] != 'j')
    return 0;
  for (std::size_t i = 1; i < id.size(); ++i)
    if (!std::isdigit(static_cast<unsigned char>(id[i])))
      return 0;
  return std::strtoull(id.c_str() + 1, nullptr, 10);
}

bool plain_id(const std::string &id) {
  if (id.empty() || id.size() > 64)
    return false;
  for (const char c : id)
    if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_'))
      return false;
  return true;
}

} // namespace

// ---- job_state -----------------------------------------------------------------------------

const char *to_string(job_state s) {
  switch (s) {
  case job_state::queued:
    return "queued";
  case job_state::running:
    return "running";
  case job_state::done:
    return "done";
  case job_state::cancelled:
    return "cancelled";
  case job_state::failed:
    return "failed";
  }
  return "queued";
}

std::optional<job_state> job_state_from_string(const std::string &name) {
  if (name == "queued")
    return job_state::queued;
  if (name == "running")
    return job_state::running;
  if (name == "done")
    return job_state::done;
  if (name == "cancelled")
    return job_state::cancelled;
  if (name == "failed")
    return job_state::failed;
  return std::nullopt;
}

// ---- the kinds -----------------------------------------------------------------------------

job_kind kind_from_op(job_op op, std::function<job_output(se::value_t &&)> split) {
  job_kind k;
  k.name = std::move(op.name);
  k.inputs = op.inputs;
  k.params = std::move(op.params);
  k.make = std::move(op.make);
  k.split = std::move(split);
  k.threading = op.threading;
  return k;
}

void register_job_kind(app &app, job_kind kind) {
  if (kind.name.empty())
    throw std::invalid_argument("register_job_kind: a kind has a name");
  if (!kind.make)
    throw std::invalid_argument("register_job_kind: " + kind.name + " has no make");
  std::shared_ptr<const param_table_entry> table = kind.params;
  auto k = std::make_shared<const job_kind>(std::move(kind));
  kind_registry &reg = app.slot<kind_registry>();
  {
    std::lock_guard<std::mutex> lk(reg.mu);
    reg.kinds[k->name] = k;
  }
  // So (params.defaults "<name>") and (params.check "<name>" dict) know it, as an op's own
  // registration does.
  if (table)
    register_param_table(app, *table);
}

std::shared_ptr<const job_kind> find_job_kind(app &app, const std::string &name) {
  kind_registry &reg = app.slot<kind_registry>();
  std::lock_guard<std::mutex> lk(reg.mu);
  const auto it = reg.kinds.find(name);
  return it == reg.kinds.end() ? nullptr : it->second;
}

std::vector<std::string> job_kind_names(app &app) {
  kind_registry &reg = app.slot<kind_registry>();
  std::lock_guard<std::mutex> lk(reg.mu);
  std::vector<std::string> names;
  names.reserve(reg.kinds.size());
  for (const auto &kv : reg.kinds)
    names.push_back(kv.first);
  return names; // std::map: sorted
}

// ---- memory_job_store ------------------------------------------------------------------------

void memory_job_store::save(const job_record &r) {
  std::lock_guard<std::mutex> lk(_mu);
  _records[r.id] = r;
}

std::vector<job_record> memory_job_store::load() {
  std::lock_guard<std::mutex> lk(_mu);
  std::vector<job_record> out;
  out.reserve(_records.size());
  for (const auto &kv : _records)
    out.push_back(kv.second);
  return out;
}

void memory_job_store::save_page(const std::string &id, std::size_t index,
                                 const std::string &text) {
  std::lock_guard<std::mutex> lk(_mu);
  _pages[id][index] = text;
}

std::optional<std::string> memory_job_store::load_page(const std::string &id, std::size_t index) {
  std::lock_guard<std::mutex> lk(_mu);
  const auto j = _pages.find(id);
  if (j == _pages.end())
    return std::nullopt;
  const auto p = j->second.find(index);
  if (p == j->second.end())
    return std::nullopt;
  return p->second;
}

void memory_job_store::erase(const std::string &id) {
  std::lock_guard<std::mutex> lk(_mu);
  _records.erase(id);
  _pages.erase(id);
}

// ---- file_job_store --------------------------------------------------------------------------

namespace {

void write_file(const std::filesystem::path &p, const std::string &text) {
  std::filesystem::create_directories(p.parent_path());
  std::ofstream out(p, std::ios::binary | std::ios::trunc);
  if (!out)
    throw std::runtime_error("cannot write " + p.string());
  out.write(text.data(), static_cast<std::streamsize>(text.size()));
  if (!out)
    throw std::runtime_error("cannot write " + p.string());
}

std::optional<std::string> read_file(const std::filesystem::path &p) {
  std::ifstream in(p, std::ios::binary);
  if (!in)
    return std::nullopt;
  std::ostringstream buf;
  buf << in.rdbuf();
  if (!in && !in.eof())
    return std::nullopt;
  return buf.str();
}

} // namespace

file_job_store::file_job_store(std::string dir) : _dir(std::move(dir)) {
  if (_dir.empty())
    throw std::invalid_argument("file_job_store: a directory");
}

void file_job_store::save(const job_record &r) {
  if (!plain_id(r.id))
    throw std::invalid_argument("file_job_store: '" + r.id + "' is no name for a file");
  std::lock_guard<std::mutex> lk(_mu);
  write_file(std::filesystem::path(_dir) / (r.id + ".job"), record_text(r));
}

std::vector<job_record> file_job_store::load() {
  std::lock_guard<std::mutex> lk(_mu);
  std::vector<job_record> out;
  _skipped = 0;
  std::error_code ec;
  if (!std::filesystem::is_directory(_dir, ec))
    return out;
  for (const std::filesystem::directory_entry &e : std::filesystem::directory_iterator(_dir, ec)) {
    if (ec)
      break;
    if (!e.is_regular_file() || e.path().extension() != ".job")
      continue;
    const std::optional<std::string> text = read_file(e.path());
    const std::optional<job_record> r = text ? read_record(*text) : std::nullopt;
    if (r)
      out.push_back(*r);
    else
      ++_skipped;
  }
  return out;
}

namespace {

// `<id>.page.<n>`, or `<id>.summary` for the summary's own index.
std::string page_file(const std::string &id, std::size_t index) {
  return index == job_store::summary_index ? id + ".summary"
                                           : id + ".page." + std::to_string(index);
}

} // namespace

void file_job_store::save_page(const std::string &id, std::size_t index, const std::string &text) {
  if (!plain_id(id))
    throw std::invalid_argument("file_job_store: '" + id + "' is no name for a file");
  std::lock_guard<std::mutex> lk(_mu);
  write_file(std::filesystem::path(_dir) / page_file(id, index), text);
}

std::optional<std::string> file_job_store::load_page(const std::string &id, std::size_t index) {
  if (!plain_id(id))
    return std::nullopt;
  std::lock_guard<std::mutex> lk(_mu);
  return read_file(std::filesystem::path(_dir) / page_file(id, index));
}

void file_job_store::erase(const std::string &id) {
  if (!plain_id(id))
    return;
  std::lock_guard<std::mutex> lk(_mu);
  std::error_code ec;
  std::filesystem::remove(std::filesystem::path(_dir) / (id + ".job"), ec);
  std::filesystem::remove(std::filesystem::path(_dir) / page_file(id, summary_index), ec);
  // Every page of that id, not the run from 0: the pages are sparse by design, since a page
  // holding an object the printer cannot write was never saved (job_service::ended).
  const std::string prefix = id + ".page.";
  for (const std::filesystem::directory_entry &f : std::filesystem::directory_iterator(_dir, ec)) {
    const std::string name = f.path().filename().string();
    if (name.compare(0, prefix.size(), prefix) == 0)
      std::filesystem::remove(f.path(), ec);
  }
}

std::size_t file_job_store::skipped() const {
  std::lock_guard<std::mutex> lk(_mu);
  return _skipped;
}

// ---- the service -----------------------------------------------------------------------------

struct job_service::impl {
  cvc::app *app = nullptr;
  std::string root = "jobs";
  std::shared_ptr<job_store> store = std::make_shared<memory_job_store>();
  mutable std::mutex mu;
  // Held while a record is saved and published, and never at the same time as `mu`: a tree write
  // runs the node's listeners there and then, and one of those may well ask this service something
  // (a panel binding jobs.<id>.progress beside a Stop button). Holding `mu` across that write would
  // deadlock on the listener's own call, and a store's file write would block every reader for as
  // long as the disk takes. This one only keeps two publishes from crossing.
  std::mutex pub_mu;
  std::size_t store_errors = 0;
  std::uint64_t next_id = 1;
  bool stopping = false;
  bool pumping = false; // a pump_queue is running: see the comment there

  // One job the service knows about. A queued one keeps its submission until it starts; a job that
  // has ended keeps its summary and whatever pages are still in memory.
  struct entry {
    job_record rec;
    job_submission sub;                       // kept while queued
    std::shared_ptr<result_job_base> job;     // while it runs
    std::function<se::value_t()> take_result; // on the scheduler thread, once
    se::value_t summary;
    std::map<std::size_t, se::value_t> pages; // those still in memory
    std::int64_t start_deadline_ms = 0;       // 0: no time limit
    // Between the moment the queue picks this job and the moment start() has its task: it counts
    // against the kind's limit from here, and nothing else may pick it.
    bool starting = false;
  };
  std::map<std::string, entry> jobs;
  std::vector<std::string> order; // by submission, oldest first
  std::map<std::string, std::string> by_key;

  std::string key_path(const std::string &id, const char *key) const {
    std::string p = root.empty() ? std::string() : root + cvc::state::SEPARATOR;
    p += id;
    p += cvc::state::SEPARATOR;
    p += key;
    return p;
  }

  // Every write goes through childThroughLinks, as Ariadne's binds write, and never throws.
  template <class T> void put(const std::string &id, const char *key, const T &v) {
    if (!app)
      return;
    try {
      cvc::state::instance(*app).childThroughLinks(key_path(id, key)).value(v);
    } catch (const std::exception &) {
    }
  }
  void put_data(const std::string &id, const std::string &key, const boost::any &v) {
    if (!app)
      return;
    try {
      cvc::state::instance(*app).childThroughLinks(key_path(id, key.c_str())).data(v);
    } catch (const std::exception &) {
    }
  }

  void publish(const job_record &r) {
    put(r.id, "kind", r.kind);
    put(r.id, "owner", r.owner);
    put(r.id, "room", r.room);
    put(r.id, "state", std::string(to_string(r.state)));
    put(r.id, "phase", r.phase);
    put(r.id, "progress", static_cast<int>(std::lround(r.progress * 100.0)));
    put(r.id, "created", std::to_string(r.created_ms));
    put(r.id, "started", std::to_string(r.started_ms));
    put(r.id, "finished", std::to_string(r.finished_ms));
    put(r.id, "error", r.error);
    put(r.id, "pages", static_cast<int>(r.pages));
    put(r.id, "summary", r.summary_text);
    put(r.id, "stats.work_ms", std::to_string(r.work_ms));
    put(r.id, "pid", r.pid);
  }

  // How many of the kind's jobs are running or on their way there. The caller holds the lock.
  std::size_t busy(const std::string &kind) const {
    std::size_t n = 0;
    for (const auto &kv : jobs)
      if (kv.second.rec.kind == kind &&
          (kv.second.rec.state == job_state::running || kv.second.starting))
        ++n;
    return n;
  }

  // The oldest queued job a kind's limit has room for, or "". The caller holds the lock.
  std::string next_startable(cvc::app &a) const {
    if (stopping)
      return std::string();
    for (const std::string &id : order) {
      const auto it = jobs.find(id);
      if (it == jobs.end() || it->second.rec.state != job_state::queued || it->second.starting)
        continue;
      const std::shared_ptr<const job_kind> k = find_job_kind(a, it->second.rec.kind);
      if (k && k->limits.concurrent && busy(it->second.rec.kind) >= k->limits.concurrent)
        continue; // that kind is full; another kind's job may still go
      return id;
    }
    return std::string();
  }

  void save(const job_record &r) {
    if (!store)
      return;
    try {
      store->save(r);
    } catch (const std::exception &) {
      ++store_errors; // losing a record must not lose the job
    }
  }

  // The caller does NOT hold `mu`, and passes a copy of the record: see pub_mu.
  void record_changed(const job_record &r) {
    std::lock_guard<std::mutex> lk(pub_mu);
    save(r);
    publish(r);
  }
  // The tree only, for a record read from a store: a read does not write.
  void announce(const job_record &r) {
    std::lock_guard<std::mutex> lk(pub_mu);
    publish(r);
  }
};

job_service::job_service(cvc::app &app) : _impl(std::make_unique<impl>()) { _impl->app = &app; }

job_service::~job_service() = default;

void job_service::root(std::string path) {
  std::lock_guard<std::mutex> lk(_impl->mu);
  _impl->root = std::move(path);
}

std::string job_service::root() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->root; // by value: the lock goes at the return, and root(path) may be running
}

std::shared_ptr<job_store> job_service::store() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->store; // by value, as root() is
}

std::size_t job_service::store_errors() const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  return _impl->store_errors;
}

void job_service::store(std::shared_ptr<job_store> s) {
  std::vector<job_record> loaded;
  bool load_failed = false;
  if (s) {
    try {
      loaded = s->load();
    } catch (const std::exception &) {
      load_failed = true; // counted below, with the lock: a store that cannot be read is not fatal
    }
  }
  // Oldest first, so `order` (and list(), which reverses it) is by age whatever order the store
  // handed them back in -- a directory's, which for ids is j1, j10, j11, j2.
  std::stable_sort(loaded.begin(), loaded.end(), [](const job_record &a, const job_record &b) {
    return a.created_ms != b.created_ms ? a.created_ms < b.created_ms : a.id < b.id;
  });
  std::vector<job_record> announce;
  std::vector<job_record> held;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    _impl->store = std::move(s);
    if (load_failed)
      ++_impl->store_errors;
    // Whatever this service already holds goes into the new store, so a store set after a submit
    // does not leave those jobs unsaved for ever.
    for (const std::string &id : _impl->order) {
      const auto it = _impl->jobs.find(id);
      if (it != _impl->jobs.end())
        held.push_back(it->second.rec);
    }
    for (job_record &r : loaded) {
      if (_impl->jobs.count(r.id))
        continue; // a job of this run wins over the store's copy of it
      if (r.running()) {
        // The process that ran it is gone: nothing is stepping it any more. Read that way here and
        // NOT written back, because a reader must not change what it reads: `cvc jobs list DIR`
        // against the directory a live app is writing would otherwise mark that app's jobs failed
        // on disk under it. A load reads the file the same way every time, so nothing is lost.
        r.state = job_state::failed;
        if (r.error.empty())
          r.error = "the process that ran it ended";
        r.finished_ms = r.finished_ms ? r.finished_ms : now_ms();
      }
      r.pid = -1;
      impl::entry e;
      e.rec = r;
      announce.push_back(r);
      if (!r.idempotency_key.empty())
        _impl->by_key[r.idempotency_key] = r.id;
      _impl->order.push_back(r.id);
      _impl->jobs.emplace(r.id, std::move(e));
      // So a later submit does not hand out an id the store already holds. (A page file left with
      // no record of its own cannot be read as another job's: page() goes by the record's own
      // count, and a page of a job this process ran comes from memory.)
      if (const std::uint64_t n = plain_id_number(r.id))
        if (n >= _impl->next_id)
          _impl->next_id = n + 1;
    }
  }
  for (const job_record &r : held)
    _impl->record_changed(r); // into the new store
  for (const job_record &r : announce)
    _impl->announce(r); // the tree only: see the comment on reading the store above
}

std::optional<job_record> job_service::record(const std::string &id) const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  const auto it = _impl->jobs.find(id);
  if (it == _impl->jobs.end())
    return std::nullopt;
  return it->second.rec;
}

std::vector<job_record> job_service::list(const job_filter &f) const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  std::vector<job_record> out;
  for (auto it = _impl->order.rbegin(); it != _impl->order.rend(); ++it) {
    const auto j = _impl->jobs.find(*it);
    if (j == _impl->jobs.end())
      continue;
    const job_record &r = j->second.rec;
    if (!f.kind.empty() && r.kind != f.kind)
      continue;
    if (!f.owner.empty() && r.owner != f.owner)
      continue;
    if (!f.room.empty() && r.room != f.room)
      continue;
    if (f.state && r.state != *f.state)
      continue;
    out.push_back(r);
    if (f.limit && out.size() >= f.limit)
      break;
  }
  return out;
}

std::size_t job_service::running(const std::string &kind) const {
  std::lock_guard<std::mutex> lk(_impl->mu);
  std::size_t n = 0;
  for (const auto &kv : _impl->jobs)
    if (kv.second.rec.running() && (kind.empty() || kv.second.rec.kind == kind))
      ++n;
  return n;
}

se::value_t job_service::summary(const std::string &id) const {
  std::shared_ptr<job_store> store;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    const auto it = _impl->jobs.find(id);
    if (it == _impl->jobs.end())
      return se::value_t();
    if (!it->second.summary.is_nil())
      return it->second.summary;
    store = _impl->store;
  }
  // Not in this process: a record another process wrote, read back from the store.
  if (!store)
    return se::value_t();
  std::optional<std::string> text;
  try {
    text = store->load_page(id, job_store::summary_index);
  } catch (const std::exception &) {
    return se::value_t();
  }
  if (!text)
    return se::value_t();
  const std::optional<se::value_t> v = read_value(*text);
  return v ? value_from_store_form(*v) : se::value_t();
}

se::value_t job_service::page(const std::string &id, std::size_t index) const {
  std::shared_ptr<job_store> store;
  {
    std::lock_guard<std::mutex> lk(_impl->mu);
    const auto it = _impl->jobs.find(id);
    if (it == _impl->jobs.end() || index >= it->second.rec.pages)
      return se::value_t();
    const auto p = it->second.pages.find(index);
    if (p != it->second.pages.end())
      return p->second;
    store = _impl->store;
  }
  if (!store)
    return se::value_t();
  std::optional<std::string> text;
  try {
    text = store->load_page(id, index);
  } catch (const std::exception &) {
    return se::value_t();
  }
  if (!text)
    return se::value_t();
  const std::optional<se::value_t> v = read_value(*text);
  return v ? value_from_store_form(*v) : se::value_t();
}

// ---- submitting and running ------------------------------------------------------------------

namespace {

// What a kind says about a submission before anything is built.
const job_kind &checked_kind(cvc::app &app, const job_submission &s,
                             std::shared_ptr<const job_kind> &hold) {
  if (s.kind.empty())
    throw std::invalid_argument("jobs.submit: a kind's name");
  hold = find_job_kind(app, s.kind);
  if (!hold) {
    std::string known;
    for (const std::string &n : job_kind_names(app))
      known += (known.empty() ? "" : ", ") + n;
    throw std::invalid_argument(
        "jobs.submit: no kind named '" + s.kind + "'" +
        (known.empty() ? std::string(" (none is registered)") : " (registered: " + known + ")"));
  }
  if (s.inputs.size() != hold->inputs)
    throw std::invalid_argument(
        "jobs.submit: " + s.kind + " takes " + std::to_string(hold->inputs) + " input" +
        (hold->inputs == 1 ? "" : "s") + ", not " + std::to_string(s.inputs.size()));
  return *hold;
}

} // namespace

std::string job_service::submit(const job_submission &s) { return submit_with(s, nullptr); }

std::string job_service::submit_in_context(const job_submission &s, se::intrinsics_context &ictx) {
  return submit_with(s, &ictx);
}

std::string job_service::submit_with(const job_submission &s, se::intrinsics_context *ictx) {
  impl &d = *_impl;
  std::shared_ptr<const job_kind> hold;
  const job_kind &kind = checked_kind(*d.app, s, hold);
  // The parameters are read here rather than at the first step, so a submit with a bad dict says
  // so at once (naming every problem) instead of failing a job nobody is watching yet.
  if (kind.params && kind.params->check) {
    const std::vector<std::string> problems = kind.params->check(s.params);
    if (!problems.empty()) {
      std::string message;
      for (const std::string &p : problems)
        message += (message.empty() ? "" : "; ") + p;
      throw std::invalid_argument(s.kind + ": " + message);
    }
  }
  // A kind with no table takes its parameters as they come, which is what a job_op with no table
  // does (register_job_op): the make reads them itself, and a typo there is its own to catch.

  // An input given as a state path is resolved HERE, while the calling program is still on the
  // stack, and the object it names is held in the submission from now on. A queued job may start
  // long after that program has gone, and a node it named may have been deleted meanwhile: keeping
  // the context to resolve the path later would read through a pointer to a context that no longer
  // exists. It also means a bad path is refused at the submit, like a bad parameter.
  job_submission resolved = s;
  if (ictx) {
    bool any_path = false;
    for (const se::value_t &v : resolved.inputs)
      any_path = any_path || std::get_if<std::string>(&v.v) != nullptr;
    if (any_path) {
      const job_call call(*d.app, *ictx, resolved.kind, resolved.inputs, resolved.params);
      for (std::size_t i = 0; i < resolved.inputs.size(); ++i) {
        if (!std::get_if<std::string>(&resolved.inputs[i].v))
          continue;
        auto obj = std::make_shared<se::data_object>();
        obj->payload = call.input_any(i); // throws std::invalid_argument, naming the path
        obj->type_name = "state path";
        resolved.inputs[i] = se::value_t(obj);
      }
    }
  }

  std::string id;
  job_record announce;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    if (!s.idempotency_key.empty()) {
      const auto seen = d.by_key.find(s.idempotency_key);
      if (seen != d.by_key.end() && d.jobs.count(seen->second))
        return seen->second; // the same submission: its own job, and nothing new started
    }
    id = "j" + std::to_string(d.next_id++);
    impl::entry e;
    e.rec.id = id;
    e.rec.kind = s.kind;
    e.rec.owner = s.owner;
    e.rec.room = s.room;
    e.rec.state = job_state::queued;
    e.rec.phase = "queued";
    e.rec.created_ms = now_ms();
    e.rec.idempotency_key = s.idempotency_key;
    e.sub = resolved;
    if (!s.idempotency_key.empty())
      d.by_key[s.idempotency_key] = id;
    d.order.push_back(id);
    announce = e.rec;
    d.jobs.emplace(id, std::move(e));
  }
  d.record_changed(announce);
  // This starts the job unless the kind is full, in which case a job of that kind ending does.
  // Either way it happens here, so a submit whose inputs the make refuses, or whose task cannot
  // start, comes back as a failed record rather than a job that quietly never ran.
  pump_queue();
  return id;
}

// Start as many queued jobs as the kinds' limits allow, oldest first. The one place a job is
// started, so the limit is counted once, under one lock, and no job is started twice.
//
// Re-entrant by design: start() ends a job whose make throws or whose task will not schedule, and
// ended() pumps again. The flag makes that inner call a no-op and leaves the work to the loop
// here, so a queue of a thousand jobs that all fail does not recurse a thousand frames deep.
void job_service::pump_queue() {
  impl &d = *_impl;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    if (d.pumping)
      return;
    d.pumping = true;
  }
  struct done {
    impl &d;
    ~done() {
      std::lock_guard<std::mutex> lk(d.mu);
      d.pumping = false;
    }
  } leaving{d};
  for (;;) {
    std::string next;
    {
      std::lock_guard<std::mutex> lk(d.mu);
      next = d.next_startable(*d.app);
      if (next.empty())
        return;
      d.jobs[next].starting = true; // nothing else picks it, and it counts against the limit
    }
    start(next); // sets `starting` back, whichever way it goes
  }
}

// Build the kind's job and schedule it. Called with the lock NOT held, from submit or from a
// finishing job's own hook (the scheduler thread).
void job_service::start(const std::string &id) {
  impl &d = *_impl;
  job_submission sub;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end())
      return;
    if (d.stopping || it->second.rec.state != job_state::queued) {
      it->second.starting = false; // it counts against its kind's limit no longer
      return;
    }
    sub = it->second.sub;
  }
  std::shared_ptr<const job_kind> kind = find_job_kind(*d.app, sub.kind);
  if (!kind)
    return; // unregistered between the submit and here

  job_start started;
  std::string failure;
  try {
    // No context: a state path among the inputs was resolved at the submit (submit_with), so
    // every input here is an object this submission holds.
    const job_call call(*d.app, sub.kind, sub.inputs, sub.params);
    started = kind->make(call);
    if (!started.job)
      failure = sub.kind + ": no job";
  } catch (const std::exception &e) {
    failure = e.what();
  }
  if (!failure.empty()) {
    ended(id, job_state::failed, failure, nullptr);
    return;
  }

  sliced_task_options opt;
  opt.kind = sub.kind;
  opt.subject = started.subject.empty() ? id : started.subject;
  opt.threading = kind->threading;
  // Deliberately unowned. opt.owner is the scheduler's kill_owner scope, which Ariadne sets to a
  // document's (ari#<n>:<prefix>) and kills wholesale when that runtime goes; a job's `owner` is a
  // principal, a different thing entirely. Putting one in the other would let a document's teardown
  // kill a job submitted by a principal of the same name -- and kill_owner runs no hook, so the
  // record would say `running` for ever. A job outlives the document that asked for it: this
  // service, through cancel() and stop(), is the only thing that stops its tasks.
  const std::shared_ptr<result_job_base> job = started.job;
  opt.on_progress = [this, id](const sliced_job &j) { this->progressed(id, j); };
  opt.on_done = [this, id](sliced_job &) { this->finished(id); };
  opt.on_cancelled = [this, id](sliced_job &) {
    this->ended(id, job_state::cancelled, std::string(), nullptr);
  };
  std::string why;
  const int pid = schedule_sliced_job(*d.app, started.job, opt, &why);
  if (pid < 0) {
    ended(id, job_state::failed, why.empty() ? std::string("the task could not start") : why,
          nullptr);
    return;
  }
  bool stale = false;
  job_record rec;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    // Cancelled, forgotten or stopped while this was building and scheduling, which all do under
    // the lock this call had let go of: the task just made is stopped below and the record stays as
    // they left it. Without this the record would go back to `running` and the cancel be lost.
    if (it == d.jobs.end() || it->second.rec.state != job_state::queued || d.stopping) {
      stale = true;
      if (it != d.jobs.end())
        it->second.starting = false;
    } else {
      impl::entry &e = it->second;
      e.starting = false;
      e.job = job;
      e.take_result = std::move(started.result);
      e.sub = job_submission(); // the inputs go back once the job holds what it needs
      e.rec.state = job_state::running;
      e.rec.phase = job->phase() ? job->phase() : "running";
      e.rec.started_ms = now_ms();
      e.rec.pid = pid;
      if (kind->limits.seconds > 0.0)
        e.start_deadline_ms =
            e.rec.started_ms + static_cast<std::int64_t>(kind->limits.seconds * 1000.0);
      rec = e.rec;
    }
  }
  if (stale) {
    // stop, not cancel: this may be running inside a scheduler hook (a job ending pumps the queue),
    // and stop_sliced_job touches no scheduler.
    stop_sliced_job(*d.app, pid);
    return;
  }
  d.record_changed(rec);
}

// The scheduler's on_progress, at most every 100 ms.
void job_service::progressed(const std::string &id, const sliced_job &j) {
  impl &d = *_impl;
  bool over_time = false;
  job_record rec;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end() || it->second.rec.ended())
      return;
    impl::entry &e = it->second;
    e.rec.progress = j.progress();
    e.rec.phase = j.phase() ? j.phase() : "running";
    over_time = e.start_deadline_ms != 0 && now_ms() > e.start_deadline_ms;
    if (over_time)
      e.rec.error = "over its time limit";
    rec = e.rec;
  }
  d.record_changed(rec);
  if (over_time)
    cancel(id);
}

// The scheduler's on_done: the job is done and did not cancel. Its result is taken here, on the
// scheduler thread, once.
void job_service::finished(const std::string &id) {
  impl &d = *_impl;
  std::shared_ptr<result_job_base> job;
  std::function<se::value_t()> take;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end() || it->second.rec.ended())
      return;
    job = it->second.job;
    take = it->second.take_result;
  }
  if (job && job->failed()) {
    ended(id, job_state::failed, job->error(), job);
    return;
  }
  se::value_t result;
  if (take) {
    try {
      result = take();
    } catch (const std::exception &e) {
      ended(id, job_state::failed, e.what(), job);
      return;
    }
  }
  ended(id, job_state::done, std::string(), job, std::move(result));
}

// One way out for every job: done, cancelled or failed. Splits the result, stores what it can, and
// starts the next queued job of the same kind.
void job_service::ended(const std::string &id, job_state state, const std::string &error,
                        const std::shared_ptr<result_job_base> &job, se::value_t result) {
  impl &d = *_impl;
  std::shared_ptr<const job_kind> kind;
  job_output out;
  job_record rec;
  std::shared_ptr<job_store> store;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end() || it->second.rec.ended())
      return;
    impl::entry &e = it->second;
    e.starting = false;
    e.rec.state = state;
    e.rec.phase = to_string(state);
    if (!error.empty())
      e.rec.error = error;
    e.rec.finished_ms = now_ms();
    e.rec.pid = -1;
    if (job)
      e.rec.work_ms = static_cast<std::int64_t>(job->work_ms());
    if (state == job_state::done)
      e.rec.progress = 1.0;
    e.job.reset();
    e.take_result = nullptr;
    e.sub = job_submission();
    store = d.store;
    kind = find_job_kind(*d.app, e.rec.kind);
  }
  // Split the result outside the lock: a kind's split is its own code.
  if (state == job_state::done) {
    if (kind && kind->split) {
      try {
        out = kind->split(std::move(result));
      } catch (const std::exception &e) {
        out = job_output();
        out.summary = se::value_t();
        std::lock_guard<std::mutex> lk(d.mu);
        const auto it = d.jobs.find(id);
        if (it != d.jobs.end()) {
          it->second.rec.state = job_state::failed;
          it->second.rec.phase = to_string(job_state::failed);
          it->second.rec.progress = 0.0;
          it->second.rec.error = std::string("splitting the result: ") + e.what();
        }
      }
    } else {
      out.summary = std::move(result);
    }
  }

  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end())
      return;
    impl::entry &e = it->second;
    e.summary = out.summary;
    e.rec.pages = out.pages.size();
    e.rec.pages_stored = 0;
    e.rec.summary_text = summary_text(out.summary);
    if (store && !out.summary.is_nil()) {
      if (const std::optional<std::string> text = value_text(out.summary)) {
        try {
          store->save_page(id, job_store::summary_index, *text);
        } catch (const std::exception &) {
          ++d.store_errors;
        }
      }
    }
    for (std::size_t i = 0; i < out.pages.size(); ++i) {
      e.pages[i] = out.pages[i];
      // A page the reader can read back goes to the store; one holding a data object stays here.
      if (store) {
        if (const std::optional<std::string> text = value_text(out.pages[i])) {
          try {
            store->save_page(id, i, *text);
            ++e.rec.pages_stored;
          } catch (const std::exception &) {
            ++d.store_errors;
          }
        }
      }
    }
    rec = e.rec;
  }
  d.record_changed(rec);
  for (std::size_t i = 0; i < out.pages.size(); ++i)
    d.put_data(id, "pages." + std::to_string(i), boost::any(out.pages[i]));
  // A job of this kind has ended, so the kind has room for the next one (and a kind whose limit
  // this job was not under may have been waiting on the scheduler all along).
  pump_queue();
}

// A line for the tree and the store: what the summary holds, short.
std::string job_service::summary_text(const se::value_t &summary) {
  if (summary.is_nil())
    return std::string();
  try {
    std::string text = se::to_string(summary);
    if (text.size() > 400)
      text = text.substr(0, 397) + "...";
    return text;
  } catch (const std::exception &) {
    return std::string();
  }
}

bool job_service::cancel(const std::string &id) {
  impl &d = *_impl;
  std::shared_ptr<result_job_base> job;
  int pid = -1;
  bool was_queued = false;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end() || it->second.rec.ended())
      return false;
    was_queued = it->second.rec.state == job_state::queued;
    job = it->second.job;
    pid = it->second.rec.pid;
  }
  if (was_queued) {
    // Nothing is stepping it: it ends here, and on_cancelled never runs. ended() pumps the queue,
    // which does NOT mean the next job starts in its place -- a job that never ran was never
    // counted against its kind's limit, and next_startable counts what is running now.
    ended(id, job_state::cancelled, std::string(), nullptr);
    return true;
  }
  if (job)
    job->cancel(); // thread-safe; the task's process then ends and on_cancelled runs
  else if (pid >= 0)
    stop_sliced_job(*d.app, pid);
  return true;
}

bool job_service::forget(const std::string &id) {
  impl &d = *_impl;
  std::shared_ptr<job_store> store;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    if (!d.jobs.count(id))
      return false;
  }
  cancel(id); // a job still running goes first
  {
    std::lock_guard<std::mutex> lk(d.mu);
    const auto it = d.jobs.find(id);
    if (it == d.jobs.end())
      return false;
    if (!it->second.rec.idempotency_key.empty())
      d.by_key.erase(it->second.rec.idempotency_key);
    d.jobs.erase(it);
    d.order.erase(std::remove(d.order.begin(), d.order.end(), id), d.order.end());
    store = d.store;
  }
  if (store) {
    try {
      store->erase(id);
    } catch (const std::exception &) {
      std::lock_guard<std::mutex> lk(d.mu);
      ++d.store_errors;
    }
  }
  if (d.app) {
    // Take the job's keys out of the tree, as state-delete does: the parent unlinks the child.
    std::lock_guard<std::mutex> lk(d.pub_mu); // not while another record is being published
    try {
      cvc::state &root = cvc::state::instance(*d.app);
      if (d.root.empty())
        root.removeChild(id);
      else if (cvc::state *parent = root.findThroughLinks(d.root))
        parent->removeChild(id);
    } catch (const std::exception &) {
    }
  }
  // The job may have been the one its kind's limit was waiting on, and a job still running when it
  // was forgotten has no record left for its hook to end, so nothing else would pump the queue.
  pump_queue();
  return true;
}

bool job_service::wait(const std::string &id, double timeout_s) {
  if (!_impl->app)
    return false;
  const auto t0 = std::chrono::steady_clock::now();
  for (;;) {
    const std::optional<job_record> r = record(id);
    if (!r)
      return false;
    if (r->ended())
      return true;
    const double left =
        timeout_s - std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    if (left <= 0.0)
      return false;
    if (r->pid >= 0) {
      // Its own task: wait_sliced_job pumps the frames, and the hook that ends the job has run by
      // the time the task is gone.
      if (!wait_sliced_job(*_impl->app, r->pid, left))
        return false;
      // Gone with its record still running: the task was stopped a way that runs no hook
      // (cancel_sliced_job, kill_owner, the scheduler's teardown), so nothing told the service.
      // Say so here rather than spinning on a record nothing will ever change again.
      if (!record(id)->ended() && !sliced_job_running(*_impl->app, r->pid)) {
        ended(id, job_state::failed, "the task was stopped from outside the job layer", nullptr);
        return true;
      }
      continue;
    }
    // Queued behind another job of its kind: a frame moves that one along, and the job that ends
    // starts this one.
    pump_a_frame(*_impl->app);
  }
}

void job_service::stop() {
  impl &d = *_impl;
  std::vector<int> pids;
  {
    std::lock_guard<std::mutex> lk(d.mu);
    d.stopping = true;
    for (auto &kv : d.jobs)
      if (kv.second.rec.running() && kv.second.rec.pid >= 0)
        pids.push_back(kv.second.rec.pid);
  }
  // Stop the tasks while the app is whole, so none of them touches it during teardown.
  for (const int pid : pids)
    cancel_sliced_job(*d.app, pid);
  std::lock_guard<std::mutex> lk(d.mu);
  for (auto &kv : d.jobs) {
    kv.second.job.reset();
    kv.second.take_result = nullptr;
  }
}

// ---- the app's service -------------------------------------------------------------------

namespace {

struct job_service_slot {
  static constexpr const char *app_slot = "cvc::job_service";
  std::mutex mu;
  std::unique_ptr<job_service> svc;
  void app_stop() {
    std::lock_guard<std::mutex> lk(mu);
    if (svc)
      svc->stop();
  }
};

} // namespace

job_service &jobs(cvc::app &app) {
  job_service_slot &s = app.slot<job_service_slot>();
  std::lock_guard<std::mutex> lk(s.mu);
  if (!s.svc)
    s.svc = std::make_unique<job_service>(app);
  return *s.svc;
}

job_service *jobs_probe(cvc::app &app) {
  job_service_slot &s = app.slot<job_service_slot>();
  std::lock_guard<std::mutex> lk(s.mu);
  return s.svc.get();
}

} // namespace cvc
